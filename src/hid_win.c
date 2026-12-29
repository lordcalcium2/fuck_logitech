#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include "hid_win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define REPLY_QUEUE_CAP 64

typedef struct {
    uint8_t data[HIDPP_LONG_LEN];
    int     len;
} HidReportItem;

typedef struct {
    G502WinHid *owner;
    HANDLE      handle;
    int         report_len;
    bool        notify_disconnect;
} ReaderArgs;

struct G502WinHid {
    HANDLE handle_long;
    HANDLE handle_short;
    int    long_in_len;
    int    long_out_len;
    int    short_in_len;

    HANDLE stop_event;
    HANDLE write_event;
    HANDLE thread_long;
    HANDLE thread_short;
    ReaderArgs args_long;
    ReaderArgs args_short;

    CRITICAL_SECTION   write_cs;
    CRITICAL_SECTION   queue_cs;
    CONDITION_VARIABLE queue_cv;
    HidReportItem      queue[REPLY_QUEUE_CAP];
    int                q_head;
    int                q_count;
    volatile LONG      disconnected;

    G502EventCallback      on_event;
    G502DisconnectCallback on_disconnect;
    void                  *cb_ctx;

    LARGE_INTEGER qpc_freq;
};

static bool wcs_icontains(const wchar_t *haystack, const wchar_t *needle)
{
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = wcslen(needle);
    for (const wchar_t *p = haystack; *p; p++) {
        if (_wcsnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static int64_t win_now_ms(void *ctx)
{
    G502WinHid *h = (G502WinHid *)ctx;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    int64_t freq = h->qpc_freq.QuadPart;
    return (now.QuadPart / freq) * 1000LL + ((now.QuadPart % freq) * 1000LL) / freq;
}

static void win_sleep_ms(void *ctx, int ms)
{
    (void)ctx;
    if (ms > 0) Sleep((DWORD)ms);
}

static void queue_push(G502WinHid *h, const uint8_t *data, int len)
{
    if (len <= 0 || len > (int)HIDPP_LONG_LEN) return;
    EnterCriticalSection(&h->queue_cs);
    if (h->q_count == REPLY_QUEUE_CAP) {
        /* Drop oldest stale reply to keep buffer bounded. */
        h->q_head = (h->q_head + 1) % REPLY_QUEUE_CAP;
        h->q_count--;
    }
    int tail = (h->q_head + h->q_count) % REPLY_QUEUE_CAP;
    memcpy(h->queue[tail].data, data, (size_t)len);
    h->queue[tail].len = len;
    h->q_count++;
    WakeConditionVariable(&h->queue_cv);
    LeaveCriticalSection(&h->queue_cs);
}

static void win_drain_replies(void *ctx)
{
    G502WinHid *h = (G502WinHid *)ctx;
    EnterCriticalSection(&h->queue_cs);
    h->q_head = 0;
    h->q_count = 0;
    LeaveCriticalSection(&h->queue_cs);
}

static DWORD WINAPI reader_thread_proc(LPVOID param)
{
    ReaderArgs *args = (ReaderArgs *)param;
    G502WinHid *h = args->owner;
    HANDLE read_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!read_ev) return 0;

    uint8_t buf[64];
    int req_len = args->report_len;
    if (req_len <= 0 || req_len > (int)sizeof(buf)) req_len = (int)HIDPP_LONG_LEN;

    for (;;) {
        if (WaitForSingleObject(h->stop_event, 0) == WAIT_OBJECT_0) {
            break;
        }

        ResetEvent(read_ev);
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = read_ev;

        DWORD got = 0;
        BOOL ok = ReadFile(args->handle, buf, (DWORD)req_len, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { read_ev, h->stop_event };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1) {
                    CancelIoEx(args->handle, &ov);
                    GetOverlappedResult(args->handle, &ov, &got, TRUE);
                    break;
                }
                if (w != WAIT_OBJECT_0) {
                    break;
                }
                ok = GetOverlappedResult(args->handle, &ov, &got, FALSE);
            }
        }

        if (!ok || got == 0) {
            if (WaitForSingleObject(h->stop_event, 0) == WAIT_OBJECT_0) {
                break;
            }
            if (args->notify_disconnect) {
                if (InterlockedExchange(&h->disconnected, 1) == 0) {
                    EnterCriticalSection(&h->queue_cs);
                    WakeAllConditionVariable(&h->queue_cv);
                    LeaveCriticalSection(&h->queue_cs);
                    if (h->on_disconnect) {
                        h->on_disconnect(h->cb_ctx);
                    }
                }
            }
            break;
        }

        if (got >= 5 &&
            (buf[0] == HIDPP_REPORT_SHORT || buf[0] == HIDPP_REPORT_LONG) &&
            buf[1] == HIDPP_DEVICE_CORDED) {
            bool is_err = (buf[2] == 0xFFu || buf[2] == 0x8Fu);
            if (!is_err && (buf[3] & 0x0Fu) == 0u) {
                if (h->on_event) {
                    h->on_event(h->cb_ctx, buf[2], (uint8_t)(buf[3] >> 4),
                                &buf[4], (size_t)(got - 4));
                }
            } else {
                queue_push(h, buf, (int)got);
            }
        }
    }

    CloseHandle(read_ev);
    return 0;
}

static bool win_write_report(void *ctx, const uint8_t *report, size_t len)
{
    G502WinHid *h = (G502WinHid *)ctx;
    if (!h || h->handle_long == INVALID_HANDLE_VALUE || InterlockedCompareExchange(&h->disconnected, 0, 0)) {
        return false;
    }

    uint8_t buf[64];
    int out_len = h->long_out_len;
    if (out_len <= 0 || out_len > (int)sizeof(buf)) out_len = (int)HIDPP_LONG_LEN;
    memset(buf, 0, (size_t)out_len);
    size_t copy = len < (size_t)out_len ? len : (size_t)out_len;
    memcpy(buf, report, copy);

    EnterCriticalSection(&h->write_cs);
    ResetEvent(h->write_event);
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = h->write_event;

    DWORD written = 0;
    BOOL ok = WriteFile(h->handle_long, buf, (DWORD)out_len, &written, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            DWORD w = WaitForSingleObject(h->write_event, 500);
            if (w == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(h->handle_long, &ov, &written, FALSE);
            } else {
                CancelIoEx(h->handle_long, &ov);
                GetOverlappedResult(h->handle_long, &ov, &written, TRUE);
                ok = FALSE;
            }
        } else if (err != ERROR_DEVICE_NOT_CONNECTED && err != ERROR_GEN_FAILURE) {
            /* Fallback to control transfer if interrupt OUT failed on a filter driver. */
            ok = HidD_SetOutputReport(h->handle_long, buf, (ULONG)out_len);
        }
    }
    LeaveCriticalSection(&h->write_cs);
    return ok ? true : false;
}

static int win_read_report(void *ctx, uint8_t *buf, size_t buf_size, int timeout_ms)
{
    G502WinHid *h = (G502WinHid *)ctx;
    if (!h) return -1;

    int64_t deadline = win_now_ms(h) + (timeout_ms > 0 ? timeout_ms : 0);
    EnterCriticalSection(&h->queue_cs);
    while (h->q_count == 0) {
        if (InterlockedCompareExchange(&h->disconnected, 0, 0) != 0) {
            LeaveCriticalSection(&h->queue_cs);
            return -1;
        }
        int64_t left = deadline - win_now_ms(h);
        if (left <= 0) {
            LeaveCriticalSection(&h->queue_cs);
            return 0;
        }
        if (!SleepConditionVariableCS(&h->queue_cv, &h->queue_cs, (DWORD)left)) {
            if (GetLastError() == ERROR_TIMEOUT) {
                if (h->q_count == 0) {
                    LeaveCriticalSection(&h->queue_cs);
                    return 0;
                }
            }
        }
    }

    HidReportItem item = h->queue[h->q_head];
    h->q_head = (h->q_head + 1) % REPLY_QUEUE_CAP;
    h->q_count--;
    LeaveCriticalSection(&h->queue_cs);

    int copy = item.len;
    if ((size_t)copy > buf_size) copy = (int)buf_size;
    memcpy(buf, item.data, (size_t)copy);
    return copy;
}

typedef struct {
    wchar_t path[512];
    int     in_len;
    int     out_len;
    bool    found;
} HidPathMatch;

static void find_g502_collections(HidPathMatch *long_match, HidPathMatch *short_match)
{
    memset(long_match, 0, sizeof(*long_match));
    memset(short_match, 0, sizeof(*short_match));

    GUID hid_guid;
    HidD_GetHidGuid(&hid_guid);

    HDEVINFO set = SetupDiGetClassDevsW(&hid_guid, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA if_data;
    memset(&if_data, 0, sizeof(if_data));
    if_data.cbSize = sizeof(if_data);

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(set, NULL, &hid_guid, idx, &if_data); idx++) {
        DWORD req_size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &if_data, NULL, 0, &req_size, NULL);
        if (req_size == 0 || req_size > 2048) continue;

        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail =
            (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(req_size);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (SetupDiGetDeviceInterfaceDetailW(set, &if_data, detail, req_size, NULL, NULL)) {
            if (wcs_icontains(detail->DevicePath, L"vid_046d") &&
                wcs_icontains(detail->DevicePath, L"pid_c08b")) {
                /* Query attributes/caps with 0 access rights so OS-exclusive handles don't fail. */
                HANDLE probe = CreateFileW(detail->DevicePath, 0,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           NULL, OPEN_EXISTING, 0, NULL);
                if (probe != INVALID_HANDLE_VALUE) {
                    HIDD_ATTRIBUTES attrs;
                    memset(&attrs, 0, sizeof(attrs));
                    attrs.Size = sizeof(attrs);

                    PHIDP_PREPARSED_DATA preparsed = NULL;
                    if (HidD_GetAttributes(probe, &attrs) &&
                        attrs.VendorID == G502_VID &&
                        attrs.ProductID == G502_PID_HERO &&
                        HidD_GetPreparsedData(probe, &preparsed)) {
                        HIDP_CAPS caps;
                        memset(&caps, 0, sizeof(caps));
                        if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS &&
                            caps.UsagePage == 0xFF00u) {
                            if (!long_match->found &&
                                caps.OutputReportByteLength == HIDPP_LONG_LEN &&
                                caps.InputReportByteLength == HIDPP_LONG_LEN) {
                                wcsncpy(long_match->path, detail->DevicePath, 511);
                                long_match->path[511] = L'\0';
                                long_match->in_len  = caps.InputReportByteLength;
                                long_match->out_len = caps.OutputReportByteLength;
                                long_match->found   = true;
                            } else if (!short_match->found &&
                                       caps.OutputReportByteLength == HIDPP_SHORT_LEN &&
                                       caps.InputReportByteLength == HIDPP_SHORT_LEN) {
                                wcsncpy(short_match->path, detail->DevicePath, 511);
                                short_match->path[511] = L'\0';
                                short_match->in_len  = caps.InputReportByteLength;
                                short_match->out_len = caps.OutputReportByteLength;
                                short_match->found   = true;
                            }
                        }
                        HidD_FreePreparsedData(preparsed);
                    }
                    CloseHandle(probe);
                }
            }
        }
        free(detail);
        if (long_match->found && short_match->found) break;
    }

    SetupDiDestroyDeviceInfoList(set);
}

G502WinHid *g502_win_hid_open(G502EventCallback on_event,
                              G502DisconnectCallback on_disconnect,
                              void *cb_ctx,
                              char *err_buf, size_t err_buf_size)
{
    HidPathMatch long_match, short_match;
    find_g502_collections(&long_match, &short_match);

    if (!long_match.found) {
        if (err_buf && err_buf_size > 0) {
            snprintf(err_buf, err_buf_size, "G502 HERO (046D:C08B) not found");
        }
        return NULL;
    }

    HANDLE h_long = CreateFileW(long_match.path,
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED, NULL);
    if (h_long == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err_buf && err_buf_size > 0) {
            snprintf(err_buf, err_buf_size,
                     "Could not open G502 HID++ interface (Win32 error %lu)",
                     (unsigned long)err);
        }
        return NULL;
    }
    HidD_SetNumInputBuffers(h_long, 64);

    HANDLE h_short = INVALID_HANDLE_VALUE;
    if (short_match.found) {
        h_short = CreateFileW(short_match.path,
                              GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED, NULL);
        if (h_short != INVALID_HANDLE_VALUE) {
            HidD_SetNumInputBuffers(h_short, 64);
        }
    }

    G502WinHid *h = (G502WinHid *)calloc(1, sizeof(G502WinHid));
    if (!h) {
        CloseHandle(h_long);
        if (h_short != INVALID_HANDLE_VALUE) CloseHandle(h_short);
        return NULL;
    }

    h->handle_long   = h_long;
    h->handle_short  = h_short;
    h->long_in_len   = long_match.in_len;
    h->long_out_len  = long_match.out_len;
    h->short_in_len  = short_match.in_len;
    h->on_event      = on_event;
    h->on_disconnect = on_disconnect;
    h->cb_ctx        = cb_ctx;
    QueryPerformanceFrequency(&h->qpc_freq);

    InitializeCriticalSection(&h->write_cs);
    InitializeCriticalSection(&h->queue_cs);
    InitializeConditionVariable(&h->queue_cv);

    h->stop_event  = CreateEventW(NULL, TRUE, FALSE, NULL);
    h->write_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!h->stop_event || !h->write_event) {
        g502_win_hid_close(h);
        return NULL;
    }

    h->args_long.owner             = h;
    h->args_long.handle            = h->handle_long;
    h->args_long.report_len        = h->long_in_len;
    h->args_long.notify_disconnect = true;
    h->thread_long = CreateThread(NULL, 0, reader_thread_proc, &h->args_long, 0, NULL);

    if (h->handle_short != INVALID_HANDLE_VALUE) {
        h->args_short.owner             = h;
        h->args_short.handle            = h->handle_short;
        h->args_short.report_len        = h->short_in_len;
        h->args_short.notify_disconnect = false;
        h->thread_short = CreateThread(NULL, 0, reader_thread_proc, &h->args_short, 0, NULL);
    }

    return h;
}

void g502_win_hid_make_transport(G502WinHid *hid, G502Transport *out)
{
    memset(out, 0, sizeof(*out));
    out->ctx           = hid;
    out->write_report  = win_write_report;
    out->read_report   = win_read_report;
    out->drain_replies = win_drain_replies;
    out->sleep_ms      = win_sleep_ms;
    out->now_ms        = win_now_ms;
    out->on_event      = hid ? hid->on_event : NULL;
    out->event_ctx     = hid ? hid->cb_ctx : NULL;
}

bool g502_win_hid_is_disconnected(const G502WinHid *hid)
{
    if (!hid) return true;
    return InterlockedCompareExchange((volatile LONG *)&hid->disconnected, 0, 0) != 0;
}

void g502_win_hid_close(G502WinHid *h)
{
    if (!h) return;

    if (h->stop_event) {
        SetEvent(h->stop_event);
    }
    if (h->handle_long != INVALID_HANDLE_VALUE) {
        CancelIoEx(h->handle_long, NULL);
    }
    if (h->handle_short != INVALID_HANDLE_VALUE) {
        CancelIoEx(h->handle_short, NULL);
    }

    if (h->thread_long) {
        WaitForSingleObject(h->thread_long, 1000);
        CloseHandle(h->thread_long);
    }
    if (h->thread_short) {
        WaitForSingleObject(h->thread_short, 1000);
        CloseHandle(h->thread_short);
    }

    if (h->handle_long != INVALID_HANDLE_VALUE) CloseHandle(h->handle_long);
    if (h->handle_short != INVALID_HANDLE_VALUE) CloseHandle(h->handle_short);
    if (h->stop_event) CloseHandle(h->stop_event);
    if (h->write_event) CloseHandle(h->write_event);

    DeleteCriticalSection(&h->write_cs);
    DeleteCriticalSection(&h->queue_cs);
    free(h);
}
