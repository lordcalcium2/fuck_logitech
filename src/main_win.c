#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <dbt.h>
#include <hidsdi.h>
#include <shellapi.h>
#include <shlobj.h>

#include "backup_ini.h"
#include "hid_win.h"
#include "hidpp.h"
#include "onboard.h"
#include "resource.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Custom window messages */
#define WM_APP_TRAY          (WM_APP + 1)
#define WM_APP_WORKER_DONE   (WM_APP + 2)
#define WM_APP_HW_EVENT      (WM_APP + 3)
#define WM_APP_DISCONNECTED  (WM_APP + 4)

/* Timers */
#define TIMER_AUTOSAVE       1
#define TIMER_RECONNECT      2

#define AUTOSAVE_DELAY_MS    800
#define RECONNECT_DELAY_MS   350

#define WND_CLASS_NAME       L"G502HeroDPIWnd"
#define MUTEX_INSTANCE_NAME  L"Local\\G502HeroDPI_SingleInstance"
#define AUTOSTART_REG_PATH   L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define AUTOSTART_REG_VAL    L"G502HeroDPI"

/* Standard dropdown actions for G6/G7/G8/G9 */
typedef struct {
    G502ButtonAction action;
    const wchar_t   *label;
} ActionChoice;

static const ActionChoice ACTION_CHOICES[] = {
    { G502_ACT_PROFILE_CYCLE, L"Cycle Profile" },
    { G502_ACT_PROFILE_NEXT,  L"Next Profile" },
    { G502_ACT_PROFILE_PREV,  L"Previous Profile" },
    { G502_ACT_PROFILE_1,     L"Switch to Profile 1" },
    { G502_ACT_PROFILE_2,     L"Switch to Profile 2" },
    { G502_ACT_PROFILE_3,     L"Switch to Profile 3" },
    { G502_ACT_PROFILE_4,     L"Switch to Profile 4" },
    { G502_ACT_PROFILE_5,     L"Switch to Profile 5" },
    { G502_ACT_DPI_UP,        L"DPI Up" },
    { G502_ACT_DPI_DOWN,      L"DPI Down" },
    { G502_ACT_DPI_CYCLE,     L"Cycle DPI" },
    { G502_ACT_DPI_SHIFT,     L"DPI Shift (Hold)" },
    { G502_ACT_DPI_DEFAULT,   L"Default DPI" },
    { G502_ACT_DISABLED,      L"Disabled" }
};
#define NUM_ACTION_CHOICES (sizeof(ACTION_CHOICES) / sizeof(ACTION_CHOICES[0]))

static const int POLLING_MS_VALUES[4] = { 1, 2, 4, 8 };
static const wchar_t *POLLING_LABELS[4] = {
    L"1000 Hz (1 ms)",
    L"500 Hz (2 ms)",
    L"250 Hz (4 ms)",
    L"125 Hz (8 ms)"
};

static const int BTN_SLOT_MAP[4] = {
    G502_BTN_PROFILE_G9,
    G502_BTN_DPI_UP_G8,
    G502_BTN_DPI_DN_G7,
    G502_BTN_SNIPER_G6
};

/* ---------------- Worker thread command queue ---------------- */

typedef enum {
    CMD_CONNECT = 1,
    CMD_RELOAD,
    CMD_SELECT_PROFILE,
    CMD_SELECT_DPI,
    CMD_SAVE_PROFILE,
    CMD_SAVE_DIRECTORY,
    CMD_APPLY_BUTTONS_ALL,
    CMD_RESTORE_INI,
    CMD_RESET_ROM,
    CMD_SHUTDOWN
} WorkerCmdType;

typedef struct WorkerCmd {
    WorkerCmdType   type;
    int             slot_idx;
    int             dpi_idx;
    uint32_t        edit_gen;
    G502Profile     profile;
    G502Directory   dir;
    G502Profile     all_profiles[G502_MAX_PROFILES];
    uint8_t         btn_bindings[4][4];
    struct WorkerCmd *next;
} WorkerCmd;

typedef struct {
    WorkerCmdType   cmd_type;
    bool            ok;
    bool            connected;
    bool            wrote_flash;
    uint32_t        edit_gen;
    char            device_name[64];
    uint16_t        dpi_min;
    uint16_t        dpi_max;
    uint16_t        dpi_step;
    bool            using_rom;
    G502Directory   dir;
    G502Profile     profiles[G502_MAX_PROFILES];
    size_t          profile_count;
    int             active_profile_idx;
    int             active_dpi_idx;
    uint8_t         feat_onboard;
    char            status_msg[256];
} WorkerResult;

/* ---------------- Global UI & App State ---------------- */

static HINSTANCE g_hinst = NULL;
static HWND      g_hwnd  = NULL;
static HMENU     g_menu  = NULL;
static HFONT     g_font  = NULL;
static HFONT     g_font_bold = NULL;
static HICON     g_app_icon  = NULL;
static HICON     g_tray_icon = NULL;
static HDEVNOTIFY g_dev_notify = NULL;
static UINT      g_msg_show_existing = 0;
static UINT      g_msg_taskbar_created = 0;
static int       g_dpi = 96;
static bool      g_tray_added = false;
static bool      g_start_hidden = false;
static bool      g_updating_ui = false;
static bool      g_closing = false;

/* Control handles */
static HWND g_ctl_header = NULL;
static HWND g_ctl_reconnect = NULL;
static HWND g_ctl_status = NULL;
static HWND g_ctl_prof_btn[G502_MAX_PROFILES];
static HWND g_ctl_prof_enabled = NULL;
static HWND g_ctl_prof_name = NULL;
static HWND g_ctl_prof_activate = NULL;
static HWND g_ctl_dpi_chk[G502_MAX_DPI_STAGES];
static HWND g_ctl_dpi_edit[G502_MAX_DPI_STAGES];
static HWND g_ctl_dpi_def[G502_MAX_DPI_STAGES];
static HWND g_ctl_dpi_shift[G502_MAX_DPI_STAGES];
static HWND g_ctl_dpi_use[G502_MAX_DPI_STAGES];
static HWND g_ctl_polling = NULL;
static HWND g_ctl_btn_combo[4]; /* G9, G8, G7, G6 */
static HWND g_ctl_apply_all = NULL;
static HWND g_ctl_min_tray = NULL;
static HWND g_ctl_save_now = NULL;

/* UI copy of mouse state */
static bool          g_connected = false;
static char          g_device_name[64] = "G502 HERO";
static uint16_t      g_dpi_min = G502_DPI_MIN;
static uint16_t      g_dpi_max = G502_DPI_MAX;
static uint16_t      g_dpi_step = G502_DPI_STEP;
static bool          g_using_rom = false;
static G502Directory g_dir;
static G502Profile   g_profiles[G502_MAX_PROFILES];
static size_t        g_profile_count = 0;
static int           g_active_profile = 0;
static int           g_active_dpi = 0;
static int           g_viewed_profile = 0;
static volatile LONG g_feat_onboard = 0;

/* Editing / Auto-save tracking */
static bool          g_profile_dirty = false;
static uint32_t      g_edit_gen = 0;
static int           g_busy_count = 0;
static G502AppPrefs  g_prefs = { .minimize_to_tray = true };
static wchar_t       g_ini_path[MAX_PATH] = L"";

/* Worker synchronization */
static HANDLE           g_worker_thread = NULL;
static HANDLE           g_worker_event = NULL;
static CRITICAL_SECTION g_worker_cs;
static WorkerCmd       *g_cmd_head = NULL;
static WorkerCmd       *g_cmd_tail = NULL;

/* ---------------- Utility Helpers ---------------- */

static int S(int px)
{
    return MulDiv(px, g_dpi, 96);
}

static void utf8_to_wide(const char *utf8, wchar_t *out, int out_chars)
{
    if (!out || out_chars <= 0) return;
    out[0] = L'\0';
    if (!utf8 || !*utf8) return;
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, out_chars);
    out[out_chars - 1] = L'\0';
}

static void wide_to_utf8(const wchar_t *wide, char *out, int out_bytes)
{
    if (!out || out_bytes <= 0) return;
    out[0] = '\0';
    if (!wide || !*wide) return;
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, out_bytes, NULL, NULL);
    out[out_bytes - 1] = '\0';
}

static void set_status_text(const wchar_t *left, const wchar_t *right)
{
    if (!g_ctl_status) return;
    if (left)  SendMessageW(g_ctl_status, SB_SETTEXTW, 0, (LPARAM)left);
    if (right) SendMessageW(g_ctl_status, SB_SETTEXTW, 1, (LPARAM)right);
}

static void set_status_utf8(const char *left_utf8, const wchar_t *right)
{
    wchar_t wbuf[256];
    utf8_to_wide(left_utf8, wbuf, 256);
    set_status_text(wbuf, right);
}

static void init_ini_path(void)
{
    wchar_t exe[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) {
            slash[1] = L'\0';
            _snwprintf(g_ini_path, MAX_PATH, L"%sg502dpi.ini", exe);
            g_ini_path[MAX_PATH - 1] = L'\0';
            return;
        }
    }
    wcscpy(g_ini_path, L"g502dpi.ini");
}

static char *read_file_text(const wchar_t *path)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 262144) {
        CloseHandle(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)sz.QuadPart + 1);
    if (!buf) {
        CloseHandle(f);
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, (DWORD)sz.QuadPart, &got, NULL);
    CloseHandle(f);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    return buf;
}

static bool write_file_atomic(const wchar_t *path, const char *text, size_t len)
{
    wchar_t tmp[MAX_PATH + 8];
    _snwprintf(tmp, MAX_PATH + 8, L"%s.tmp", path);
    tmp[MAX_PATH + 7] = L'\0';

    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(f, text, (DWORD)len, &written, NULL);
    FlushFileBuffers(f);
    CloseHandle(f);
    if (!ok || written != (DWORD)len) {
        DeleteFileW(tmp);
        return false;
    }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return false;
    }
    return true;
}

static void save_ini_backup(void)
{
    char buf[8192];
    size_t n = g502_ini_format(&g_prefs,
                               g_profile_count > 0 ? &g_dir : NULL,
                               g_profile_count > 0 ? g_profiles : NULL,
                               g_profile_count,
                               buf, sizeof(buf));
    if (n == 0) return;

    if (!write_file_atomic(g_ini_path, buf, n)) {
        /* Fallback to %LOCALAPPDATA%\g502dpi.ini if running from a read-only folder. */
        wchar_t appdata[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, appdata))) {
            wchar_t fallback[MAX_PATH];
            _snwprintf(fallback, MAX_PATH, L"%s\\g502dpi.ini", appdata);
            fallback[MAX_PATH - 1] = L'\0';
            if (write_file_atomic(fallback, buf, n)) {
                wcscpy(g_ini_path, fallback);
            }
        }
    }
}

static void load_ini_prefs(void)
{
    char *txt = read_file_text(g_ini_path);
    if (!txt) {
        wchar_t appdata[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, appdata))) {
            wchar_t fallback[MAX_PATH];
            _snwprintf(fallback, MAX_PATH, L"%s\\g502dpi.ini", appdata);
            fallback[MAX_PATH - 1] = L'\0';
            txt = read_file_text(fallback);
            if (txt) wcscpy(g_ini_path, fallback);
        }
    }
    if (txt) {
        g502_ini_parse_prefs(txt, &g_prefs);
        free(txt);
    }
}

/* ---------------- Windows Autostart (HKCU Run) ---------------- */

static bool is_autostart_enabled(void)
{
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_REG_PATH, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, size = 0;
    LONG rc = RegQueryValueExW(key, AUTOSTART_REG_VAL, NULL, &type, NULL, &size);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > 2);
}

static bool set_autostart_enabled(bool enable)
{
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_REG_PATH, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc;
    if (enable) {
        wchar_t exe[MAX_PATH];
        wchar_t val[MAX_PATH + 16];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        _snwprintf(val, MAX_PATH + 16, L"\"%s\" --tray", exe);
        val[MAX_PATH + 15] = L'\0';
        DWORD bytes = (DWORD)((wcslen(val) + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(key, AUTOSTART_REG_VAL, 0, REG_SZ, (const BYTE *)val, bytes);
    } else {
        rc = RegDeleteValueW(key, AUTOSTART_REG_VAL);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

/* ---------------- Dynamic Crisp Icon Rendering ---------------- */

static HICON create_badge_icon(int size, const wchar_t *text, COLORREF bg_col, COLORREF fg_col)
{
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);

    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size        = sizeof(bi);
    bi.bV5Width       = size;
    bi.bV5Height      = -size;
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000u;
    bi.bV5GreenMask   = 0x0000FF00u;
    bi.bV5BlueMask    = 0x000000FFu;
    bi.bV5AlphaMask   = 0xFF000000u;

    uint32_t *pixels = NULL;
    HBITMAP hbm_color = CreateDIBSection(screen, (BITMAPINFO *)&bi, DIB_RGB_COLORS,
                                         (void **)&pixels, NULL, 0);
    HBITMAP hbm_mask  = CreateBitmap(size, size, 1, 1, NULL);

    HGDIOBJ old_bm = SelectObject(mem, hbm_color);

    RECT rc = { 0, 0, size, size };
    HBRUSH br_bg = CreateSolidBrush(bg_col);
    FillRect(mem, &rc, br_bg);
    DeleteObject(br_bg);

    /* Subtle 1px dark border */
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(20, 24, 30));
    HGDIOBJ old_pen = SelectObject(mem, pen);
    HGDIOBJ old_br  = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Rectangle(mem, 0, 0, size, size);
    SelectObject(mem, old_br);
    SelectObject(mem, old_pen);
    DeleteObject(pen);

    HFONT f = CreateFontW(-(size * 3 / 4), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ old_f = SelectObject(mem, f);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, fg_col);
    DrawTextW(mem, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem, old_f);
    DeleteObject(f);

    /* Ensure alpha channel is 0xFF for all pixels (GDI leaves alpha 0). */
    GdiFlush();
    if (pixels) {
        int total = size * size;
        for (int i = 0; i < total; i++) {
            pixels[i] |= 0xFF000000u;
        }
    }

    SelectObject(mem, old_bm);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);

    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon    = TRUE;
    ii.hbmMask  = hbm_mask;
    ii.hbmColor = hbm_color;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(hbm_color);
    DeleteObject(hbm_mask);
    return icon;
}

static void update_tray_icon(void)
{
    if (!g_hwnd) return;

    wchar_t badge[4] = L"-";
    COLORREF bg = RGB(96, 96, 96);
    wchar_t tip[128];

    if (g_connected && g_profile_count > 0) {
        int p = g_active_profile;
        if (p < 0 || (size_t)p >= g_profile_count) p = 0;
        _snwprintf(badge, 4, L"%d", p + 1);
        bg = RGB(24, 90, 160);

        char pname_u8[64];
        wchar_t pname[48];
        g502_profile_get_name_utf8(&g_profiles[p], pname_u8, sizeof(pname_u8));
        if (pname_u8[0]) {
            utf8_to_wide(pname_u8, pname, 48);
        } else {
            _snwprintf(pname, 48, L"Profile %d", p + 1);
        }

        uint16_t cur_dpi = 0;
        if (g_active_dpi >= 0 && g_active_dpi < G502_MAX_DPI_STAGES) {
            cur_dpi = g_profiles[p].dpi[g_active_dpi];
        }
        if (cur_dpi == 0) cur_dpi = g_profiles[p].dpi[0];

        _snwprintf(tip, 128, L"G502 HERO: P%d (%s) - %u DPI", p + 1, pname, (unsigned)cur_dpi);
    } else {
        wcscpy(tip, L"G502 HERO DPI - Disconnected");
    }
    tip[127] = L'\0';

    int tray_sz = GetSystemMetrics(SM_CXSMICON);
    if (tray_sz < 16) tray_sz = 16;
    HICON new_icon = create_badge_icon(tray_sz, badge, bg, RGB(255, 255, 255));
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g_hwnd;
    nid.uID              = 1;
    nid.uFlags           = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon            = new_icon;
    wcsncpy(nid.szTip, tip, 127);

    if (!g_tray_added) {
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            g_tray_added = true;
        }
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    if (g_tray_icon) DestroyIcon(g_tray_icon);
    g_tray_icon = new_icon;
}

static void remove_tray_icon(void)
{
    if (g_tray_added && g_hwnd) {
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd   = g_hwnd;
        nid.uID    = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_tray_added = false;
    }
    if (g_tray_icon) {
        DestroyIcon(g_tray_icon);
        g_tray_icon = NULL;
    }
}

/* ---------------- Worker Thread Implementation ---------------- */

static void on_hid_hw_event(void *ctx, uint8_t feat_idx, uint8_t event_id,
                            const uint8_t *params, size_t len)
{
    (void)ctx;
    if (!g_hwnd) return;
    LONG onboard_idx = InterlockedCompareExchange(&g_feat_onboard, 0, 0);
    if (onboard_idx == 0 || feat_idx != (uint8_t)onboard_idx) return;

    if (event_id == 0 && len >= 2) {
        uint16_t sec = (uint16_t)(((uint16_t)params[0] << 8) | params[1]);
        PostMessageW(g_hwnd, WM_APP_HW_EVENT, 0, (LPARAM)sec);
    } else if (event_id == 1 && len >= 1) {
        PostMessageW(g_hwnd, WM_APP_HW_EVENT, 1, (LPARAM)params[0]);
    }
}

static void on_hid_disconnected(void *ctx)
{
    (void)ctx;
    if (g_hwnd) {
        PostMessageW(g_hwnd, WM_APP_DISCONNECTED, 0, 0);
    }
}

static void worker_enqueue(WorkerCmd *cmd)
{
    cmd->next = NULL;
    EnterCriticalSection(&g_worker_cs);
    if (g_cmd_tail) {
        g_cmd_tail->next = cmd;
        g_cmd_tail = cmd;
    } else {
        g_cmd_head = g_cmd_tail = cmd;
    }
    LeaveCriticalSection(&g_worker_cs);
    SetEvent(g_worker_event);
}

static WorkerCmd *worker_dequeue(void)
{
    EnterCriticalSection(&g_worker_cs);
    WorkerCmd *cmd = g_cmd_head;
    if (cmd) {
        g_cmd_head = cmd->next;
        if (!g_cmd_head) g_cmd_tail = NULL;
        cmd->next = NULL;
    }
    LeaveCriticalSection(&g_worker_cs);
    return cmd;
}

static void post_result(const WorkerResult *src)
{
    if (!g_hwnd) return;
    WorkerResult *copy = (WorkerResult *)malloc(sizeof(WorkerResult));
    if (!copy) return;
    *copy = *src;
    if (!PostMessageW(g_hwnd, WM_APP_WORKER_DONE, 0, (LPARAM)copy)) {
        free(copy);
    }
}

static void fill_result_from_dev(WorkerResult *res, const G502Device *dev, bool connected)
{
    res->connected = connected;
    if (!connected) return;
    snprintf(res->device_name, sizeof(res->device_name), "%s", dev->device_name);
    res->dpi_min            = dev->dpi_min;
    res->dpi_max            = dev->dpi_max;
    res->dpi_step           = dev->dpi_step;
    res->using_rom          = dev->using_rom;
    res->dir                = dev->dir;
    res->profile_count      = dev->profile_count;
    memcpy(res->profiles, dev->profiles, sizeof(res->profiles));
    res->active_profile_idx = dev->active_profile_idx;
    res->active_dpi_idx     = dev->active_dpi_idx;
    res->feat_onboard       = dev->feat_onboard;
}

static DWORD WINAPI worker_thread_proc(LPVOID param)
{
    (void)param;
    G502WinHid *hid = NULL;
    G502Device  dev;
    bool        connected = false;
    memset(&dev, 0, sizeof(dev));

    for (;;) {
        WorkerCmd *cmd = worker_dequeue();
        if (!cmd) {
            WaitForSingleObject(g_worker_event, INFINITE);
            continue;
        }

        if (cmd->type == CMD_SHUTDOWN) {
            free(cmd);
            break;
        }

        WorkerResult res;
        memset(&res, 0, sizeof(res));
        res.cmd_type = cmd->type;
        res.edit_gen = cmd->edit_gen;

        /* Detect stale disconnected handle before issuing a new command. */
        if (connected && g502_win_hid_is_disconnected(hid)) {
            g502_win_hid_close(hid);
            hid = NULL;
            connected = false;
            InterlockedExchange(&g_feat_onboard, 0);
        }

        if (cmd->type == CMD_CONNECT) {
            if (hid) {
                g502_win_hid_close(hid);
                hid = NULL;
                connected = false;
                InterlockedExchange(&g_feat_onboard, 0);
            }
            char err[160] = "";
            hid = g502_win_hid_open(on_hid_hw_event, on_hid_disconnected, NULL, err, sizeof(err));
            if (!hid) {
                res.ok = false;
                snprintf(res.status_msg, sizeof(res.status_msg), "%s",
                         err[0] ? err : "G502 HERO not found");
            } else {
                G502Transport io;
                g502_win_hid_make_transport(hid, &io);
                G502Status st = g502_dev_init(&dev, &io);
                if (st != G502_OK) {
                    res.ok = false;
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Connected but HID++ init failed: %s", dev.last_error);
                    g502_win_hid_close(hid);
                    hid = NULL;
                    connected = false;
                } else {
                    connected = true;
                    InterlockedExchange(&g_feat_onboard, (LONG)dev.feat_onboard);
                    res.ok = true;
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             dev.using_rom
                                 ? "Connected (%s) - Factory ROM profiles (will init flash on first edit)"
                                 : "Connected (%s) - Onboard memory active",
                             dev.device_name);
                }
            }
            fill_result_from_dev(&res, &dev, connected);
            post_result(&res);
            free(cmd);
            continue;
        }

        if (!connected) {
            res.ok = false;
            snprintf(res.status_msg, sizeof(res.status_msg), "Mouse not connected");
            fill_result_from_dev(&res, &dev, false);
            post_result(&res);
            free(cmd);
            continue;
        }

        G502Status st = G502_OK;
        switch (cmd->type) {
            case CMD_RELOAD:
                st = g502_dev_load_all(&dev);
                res.ok = (st == G502_OK);
                snprintf(res.status_msg, sizeof(res.status_msg),
                         res.ok ? "Reloaded all onboard profiles from mouse" : "Reload failed: %s",
                         dev.last_error);
                break;

            case CMD_SELECT_PROFILE:
                st = g502_dev_select_profile(&dev, cmd->slot_idx);
                res.ok = (st == G502_OK);
                if (res.ok) {
                    uint16_t d = dev.profiles[dev.active_profile_idx].dpi[dev.active_dpi_idx];
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Active: Profile %d (%u DPI)", dev.active_profile_idx + 1, (unsigned)d);
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Profile switch failed: %s", dev.last_error);
                }
                break;

            case CMD_SELECT_DPI:
                st = g502_dev_select_dpi(&dev, cmd->dpi_idx);
                res.ok = (st == G502_OK);
                if (res.ok) {
                    uint16_t d = dev.profiles[dev.active_profile_idx].dpi[dev.active_dpi_idx];
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Switched to Stage %d (%u DPI)", dev.active_dpi_idx + 1, (unsigned)d);
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "DPI switch failed: %s", dev.last_error);
                }
                break;

            case CMD_SAVE_PROFILE: {
                bool wrote = false;
                int dpi_hint = cmd->dpi_idx;
                st = g502_dev_save_profile(&dev, cmd->slot_idx, &cmd->profile, &dpi_hint, &wrote);
                res.ok = (st == G502_OK);
                res.wrote_flash = wrote;
                if (res.ok) {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             wrote ? "Saved Profile %d to mouse flash (verified) + g502dpi.ini"
                                   : "Profile %d already up to date in mouse flash",
                             cmd->slot_idx + 1);
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Flash save failed: %s", dev.last_error);
                }
                break;
            }

            case CMD_SAVE_DIRECTORY: {
                bool wrote = false;
                st = g502_dev_save_directory(&dev, &cmd->dir, &wrote);
                res.ok = (st == G502_OK);
                res.wrote_flash = wrote;
                if (res.ok) {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             wrote ? "Saved enabled profiles to mouse flash (verified) + g502dpi.ini"
                                   : "Profile list unchanged");
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Directory save failed: %s", dev.last_error);
                }
                break;
            }

            case CMD_APPLY_BUTTONS_ALL: {
                int written_count = 0;
                for (size_t i = 0; i < dev.profile_count; i++) {
                    G502Profile p = dev.profiles[i];
                    for (int b = 0; b < 4; b++) {
                        memcpy(p.buttons[BTN_SLOT_MAP[b]], cmd->btn_bindings[b], 4);
                    }
                    bool wrote = false;
                    int d = dev.active_dpi_idx;
                    st = g502_dev_save_profile(&dev, (int)i, &p, &d, &wrote);
                    if (st != G502_OK) break;
                    if (wrote) written_count++;
                }
                res.ok = (st == G502_OK);
                res.wrote_flash = (written_count > 0);
                if (res.ok) {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Applied switching buttons across all profiles (%d updated in flash)",
                             written_count);
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Apply-all failed: %s", dev.last_error);
                }
                break;
            }

            case CMD_RESTORE_INI: {
                int written_count = 0;
                for (size_t i = 0; i < dev.profile_count; i++) {
                    bool wrote = false;
                    int d = dev.active_dpi_idx;
                    st = g502_dev_save_profile(&dev, (int)i, &cmd->all_profiles[i], &d, &wrote);
                    if (st != G502_OK) break;
                    if (wrote) written_count++;
                }
                if (st == G502_OK) {
                    bool dir_wrote = false;
                    st = g502_dev_save_directory(&dev, &cmd->dir, &dir_wrote);
                    if (dir_wrote) written_count++;
                }
                res.ok = (st == G502_OK);
                res.wrote_flash = (written_count > 0);
                if (res.ok) {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Restored profiles from g502dpi.ini to mouse flash (verified)");
                } else {
                    snprintf(res.status_msg, sizeof(res.status_msg),
                             "Restore failed: %s", dev.last_error);
                }
                break;
            }

            case CMD_RESET_ROM:
                st = g502_dev_reset_to_rom(&dev);
                res.ok = (st == G502_OK);
                res.wrote_flash = res.ok;
                snprintf(res.status_msg, sizeof(res.status_msg),
                         res.ok ? "Reset all 5 user profiles to factory defaults (verified)"
                                : "Factory reset failed: %s",
                         dev.last_error);
                break;

            default:
                break;
        }

        if (st == G502_ERR_IO || g502_win_hid_is_disconnected(hid)) {
            g502_win_hid_close(hid);
            hid = NULL;
            connected = false;
            InterlockedExchange(&g_feat_onboard, 0);
        }

        fill_result_from_dev(&res, &dev, connected);
        post_result(&res);
        free(cmd);
    }

    if (hid) {
        g502_win_hid_close(hid);
        hid = NULL;
    }
    InterlockedExchange(&g_feat_onboard, 0);
    return 0;
}

static void dispatch_cmd(WorkerCmd *cmd, const wchar_t *busy_msg)
{
    g_busy_count++;
    if (busy_msg) {
        set_status_text(busy_msg, L"Working...");
    }
    worker_enqueue(cmd);
}

static void request_connect(void)
{
    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) return;
    cmd->type = CMD_CONNECT;
    dispatch_cmd(cmd, L"Searching for wired G502 HERO (046D:C08B)...");
}

/* ---------------- UI <-> Model Sync ---------------- */

static void populate_button_combo(HWND combo, const uint8_t binding[4])
{
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);

    G502ButtonAction act = g502_binding_to_action(binding);
    int select_idx = 0;

    if (act == G502_ACT_CUSTOM) {
        char desc[64];
        g502_binding_describe(binding, desc, sizeof(desc));
        wchar_t label[96];
        wchar_t wdesc[64];
        utf8_to_wide(desc, wdesc, 64);
        _snwprintf(label, 96, L"(Keep: %s)", wdesc);
        label[95] = L'\0';
        int idx = (int)SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)label);
        SendMessageW(combo, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)G502_ACT_CUSTOM);
        select_idx = idx;
    }

    for (size_t i = 0; i < NUM_ACTION_CHOICES; i++) {
        int idx = (int)SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)ACTION_CHOICES[i].label);
        SendMessageW(combo, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)ACTION_CHOICES[i].action);
        if (ACTION_CHOICES[i].action == act) {
            select_idx = idx;
        }
    }

    SendMessageW(combo, CB_SETCURSEL, (WPARAM)select_idx, 0);
}

static G502ButtonAction combo_selected_action(HWND combo)
{
    LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR) return G502_ACT_CUSTOM;
    return (G502ButtonAction)SendMessageW(combo, CB_GETITEMDATA, (WPARAM)sel, 0);
}

static void refresh_header_and_profile_buttons(void)
{
    if (!g_connected || g_profile_count == 0) {
        SetWindowTextW(g_ctl_header, L"Mouse: Not connected (plug in wired G502 HERO)");
        for (int i = 0; i < G502_MAX_PROFILES; i++) {
            wchar_t lbl[32];
            _snwprintf(lbl, 32, L"Profile %d", i + 1);
            SetWindowTextW(g_ctl_prof_btn[i], lbl);
            SendMessageW(g_ctl_prof_btn[i], BM_SETCHECK, BST_UNCHECKED, 0);
            EnableWindow(g_ctl_prof_btn[i], FALSE);
        }
        return;
    }

    int ap = g_active_profile;
    if (ap < 0 || (size_t)ap >= g_profile_count) ap = 0;
    int ad = g_active_dpi;
    if (ad < 0 || ad >= G502_MAX_DPI_STAGES) ad = 0;
    uint16_t live_dpi = g_profiles[ap].dpi[ad];
    if (live_dpi == 0) live_dpi = g_profiles[ap].dpi[0];

    wchar_t wdev[64];
    utf8_to_wide(g_device_name, wdev, 64);

    wchar_t hdr[160];
    _snwprintf(hdr, 160, L"%s  |  Live: Profile %d - %u DPI",
               wdev, ap + 1, (unsigned)live_dpi);
    hdr[159] = L'\0';
    SetWindowTextW(g_ctl_header, hdr);

    for (int i = 0; i < G502_MAX_PROFILES; i++) {
        bool exists = ((size_t)i < g_profile_count);
        EnableWindow(g_ctl_prof_btn[i], exists);
        if (!exists) continue;

        bool enabled = (i < (int)g_dir.count) ? g_dir.entries[i].enabled : true;
        char name_u8[64];
        g502_profile_get_name_utf8(&g_profiles[i], name_u8, sizeof(name_u8));

        wchar_t lbl[48];
        if (!enabled) {
            _snwprintf(lbl, 48, L"%d (off)", i + 1);
        } else if (name_u8[0]) {
            wchar_t wn[32];
            utf8_to_wide(name_u8, wn, 32);
            if (wcslen(wn) > 9) {
                wn[8] = L'.';
                wn[9] = L'\0';
            }
            _snwprintf(lbl, 48, L"%s%d: %s", (i == ap) ? L"* " : L"", i + 1, wn);
        } else {
            _snwprintf(lbl, 48, L"%sP%d", (i == ap) ? L"* " : L"", i + 1);
        }
        lbl[47] = L'\0';
        SetWindowTextW(g_ctl_prof_btn[i], lbl);
        SendMessageW(g_ctl_prof_btn[i], BM_SETCHECK,
                     (i == g_viewed_profile) ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(g_ctl_prof_btn[i], WM_SETFONT,
                     (WPARAM)((i == ap) ? g_font_bold : g_font), TRUE);
    }
}

static void refresh_editor_controls(bool overwrite_text_fields)
{
    g_updating_ui = true;

    bool has_prof = (g_connected && g_profile_count > 0 &&
                     g_viewed_profile >= 0 && (size_t)g_viewed_profile < g_profile_count);

    EnableWindow(g_ctl_prof_enabled, has_prof);
    EnableWindow(g_ctl_prof_name, has_prof);
    EnableWindow(g_ctl_polling, has_prof);
    EnableWindow(g_ctl_apply_all, has_prof);
    EnableWindow(g_ctl_save_now, has_prof);
    for (int b = 0; b < 4; b++) EnableWindow(g_ctl_btn_combo[b], has_prof);

    if (!has_prof) {
        EnableWindow(g_ctl_prof_activate, FALSE);
        for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
            EnableWindow(g_ctl_dpi_chk[i], FALSE);
            EnableWindow(g_ctl_dpi_edit[i], FALSE);
            EnableWindow(g_ctl_dpi_def[i], FALSE);
            EnableWindow(g_ctl_dpi_shift[i], FALSE);
            EnableWindow(g_ctl_dpi_use[i], FALSE);
        }
        g_updating_ui = false;
        return;
    }

    const G502Profile *p = &g_profiles[g_viewed_profile];
    bool prof_enabled = ((size_t)g_viewed_profile < g_dir.count)
                        ? g_dir.entries[g_viewed_profile].enabled
                        : true;
    bool is_active_prof = (g_viewed_profile == g_active_profile);

    SendMessageW(g_ctl_prof_enabled, BM_SETCHECK, prof_enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    if (is_active_prof) {
        SetWindowTextW(g_ctl_prof_activate, L"Active");
        EnableWindow(g_ctl_prof_activate, FALSE);
    } else {
        SetWindowTextW(g_ctl_prof_activate, L"Activate");
        EnableWindow(g_ctl_prof_activate, prof_enabled ? TRUE : FALSE);
    }

    if (overwrite_text_fields) {
        char name_u8[64];
        wchar_t wname[64];
        g502_profile_get_name_utf8(p, name_u8, sizeof(name_u8));
        utf8_to_wide(name_u8, wname, 64);
        SetWindowTextW(g_ctl_prof_name, wname);
    }

    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        bool stage_on = (p->dpi[i] != 0 && p->dpi[i] != 0xFFFFu);
        EnableWindow(g_ctl_dpi_chk[i], TRUE);
        SendMessageW(g_ctl_dpi_chk[i], BM_SETCHECK, stage_on ? BST_CHECKED : BST_UNCHECKED, 0);

        EnableWindow(g_ctl_dpi_edit[i], stage_on);
        if (overwrite_text_fields) {
            if (stage_on) {
                wchar_t num[16];
                _snwprintf(num, 16, L"%u", (unsigned)p->dpi[i]);
                SetWindowTextW(g_ctl_dpi_edit[i], num);
            } else {
                SetWindowTextW(g_ctl_dpi_edit[i], L"");
            }
        }

        EnableWindow(g_ctl_dpi_def[i], stage_on);
        SendMessageW(g_ctl_dpi_def[i], BM_SETCHECK,
                     (stage_on && p->default_dpi_index == i) ? BST_CHECKED : BST_UNCHECKED, 0);

        EnableWindow(g_ctl_dpi_shift[i], stage_on);
        SendMessageW(g_ctl_dpi_shift[i], BM_SETCHECK,
                     (stage_on && p->shift_dpi_index == i) ? BST_CHECKED : BST_UNCHECKED, 0);

        bool is_live_dpi = (is_active_prof && stage_on && g_active_dpi == i);
        if (is_live_dpi) {
            SetWindowTextW(g_ctl_dpi_use[i], L"* Active");
            EnableWindow(g_ctl_dpi_use[i], FALSE);
        } else {
            SetWindowTextW(g_ctl_dpi_use[i], L"Use");
            EnableWindow(g_ctl_dpi_use[i], (stage_on && is_active_prof) ? TRUE : FALSE);
        }
    }

    int poll_sel = 0;
    for (int i = 0; i < 4; i++) {
        if (POLLING_MS_VALUES[i] == p->report_interval_ms) {
            poll_sel = i;
            break;
        }
    }
    SendMessageW(g_ctl_polling, CB_SETCURSEL, (WPARAM)poll_sel, 0);

    for (int b = 0; b < 4; b++) {
        populate_button_combo(g_ctl_btn_combo[b], p->buttons[BTN_SLOT_MAP[b]]);
    }

    g_updating_ui = false;
}

static void refresh_all_ui(bool overwrite_text_fields)
{
    refresh_header_and_profile_buttons();
    refresh_editor_controls(overwrite_text_fields);
    update_tray_icon();

    if (g_menu) {
        CheckMenuItem(g_menu, IDM_OPT_MIN_TRAY,
                      MF_BYCOMMAND | (g_prefs.minimize_to_tray ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(g_menu, IDM_OPT_AUTOSTART,
                      MF_BYCOMMAND | (is_autostart_enabled() ? MF_CHECKED : MF_UNCHECKED));
    }
    if (g_ctl_min_tray) {
        g_updating_ui = true;
        SendMessageW(g_ctl_min_tray, BM_SETCHECK,
                     g_prefs.minimize_to_tray ? BST_CHECKED : BST_UNCHECKED, 0);
        g_updating_ui = false;
    }
}

/* Read the currently displayed profile form into a G502Profile struct (based on existing raw bytes). */
static void read_profile_from_ui(int slot_idx, G502Profile *out)
{
    *out = g_profiles[slot_idx];

    wchar_t wname[64];
    GetWindowTextW(g_ctl_prof_name, wname, 64);
    char name_u8[128];
    wide_to_utf8(wname, name_u8, sizeof(name_u8));
    g502_profile_set_name_utf8(out, name_u8);

    int def_idx = 0;
    int shift_idx = 0;
    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        bool on = (SendMessageW(g_ctl_dpi_chk[i], BM_GETCHECK, 0, 0) == BST_CHECKED);
        if (on) {
            wchar_t num[32];
            GetWindowTextW(g_ctl_dpi_edit[i], num, 32);
            int val = _wtoi(num);
            if (val <= 0) val = (out->dpi[i] > 0) ? (int)out->dpi[i] : 800;
            out->dpi[i] = g502_clamp_dpi(val, g_dpi_min, g_dpi_max, g_dpi_step);
        } else {
            out->dpi[i] = 0;
        }
        if (SendMessageW(g_ctl_dpi_def[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
            def_idx = i;
        }
        if (SendMessageW(g_ctl_dpi_shift[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
            shift_idx = i;
        }
    }
    out->default_dpi_index = (uint8_t)def_idx;
    out->shift_dpi_index   = (uint8_t)shift_idx;

    LRESULT poll_sel = SendMessageW(g_ctl_polling, CB_GETCURSEL, 0, 0);
    if (poll_sel >= 0 && poll_sel < 4) {
        out->report_interval_ms = (uint8_t)POLLING_MS_VALUES[poll_sel];
    }

    for (int b = 0; b < 4; b++) {
        G502ButtonAction act = combo_selected_action(g_ctl_btn_combo[b]);
        uint8_t encoded_btn[4];
        g502_action_to_binding(act, g_profiles[slot_idx].buttons[BTN_SLOT_MAP[b]], encoded_btn);
        memcpy(out->buttons[BTN_SLOT_MAP[b]], encoded_btn, 4);
    }
}

static void flush_profile_save_now(void)
{
    KillTimer(g_hwnd, TIMER_AUTOSAVE);
    if (!g_connected || g_profile_count == 0) {
        g_profile_dirty = false;
        return;
    }

    int slot = g_viewed_profile;
    if (slot < 0 || (size_t)slot >= g_profile_count) return;

    G502Profile edited;
    read_profile_from_ui(slot, &edited);

    int active_dpi_hint = g_active_dpi;
    g502_profile_normalize_dpi(&edited, (slot == g_active_profile) ? &active_dpi_hint : NULL);

    /* Update local UI cache immediately so controls reflect normalized DPI values cleanly. */
    g_profiles[slot] = edited;
    g_profile_dirty = false;

    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) return;
    cmd->type     = CMD_SAVE_PROFILE;
    cmd->slot_idx = slot;
    cmd->dpi_idx  = active_dpi_hint;
    cmd->edit_gen = g_edit_gen;
    cmd->profile  = edited;
    dispatch_cmd(cmd, L"Saving to mouse flash...");
}

static void schedule_autosave(void)
{
    if (!g_connected || g_profile_count == 0) return;
    g_profile_dirty = true;
    g_edit_gen++;
    SetTimer(g_hwnd, TIMER_AUTOSAVE, AUTOSAVE_DELAY_MS, NULL);
    set_status_text(L"Unsaved edit (auto-saving to mouse flash...)", L"Pending");
}

static void save_profile_immediately(void)
{
    if (!g_connected || g_profile_count == 0) return;
    g_edit_gen++;
    flush_profile_save_now();
}

/* ---------------- Actions ---------------- */

static void handle_profile_button_click(int slot)
{
    if (!g_connected || slot < 0 || (size_t)slot >= g_profile_count) return;
    if (g_profile_dirty) {
        flush_profile_save_now();
    }
    g_viewed_profile = slot;
    refresh_all_ui(true);

    bool enabled = ((size_t)slot < g_dir.count) ? g_dir.entries[slot].enabled : true;
    if (enabled && slot != g_active_profile) {
        WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
        if (!cmd) return;
        cmd->type     = CMD_SELECT_PROFILE;
        cmd->slot_idx = slot;
        dispatch_cmd(cmd, L"Switching active profile on mouse...");
    }
}

static void handle_enabled_checkbox_click(void)
{
    if (!g_connected || (size_t)g_viewed_profile >= g_dir.count) return;
    bool want_on = (SendMessageW(g_ctl_prof_enabled, BM_GETCHECK, 0, 0) == BST_CHECKED);

    if (!want_on) {
        int enabled_count = 0;
        for (size_t i = 0; i < g_dir.count; i++) {
            if (g_dir.entries[i].enabled) enabled_count++;
        }
        if (enabled_count <= 1) {
            g_updating_ui = true;
            SendMessageW(g_ctl_prof_enabled, BM_SETCHECK, BST_CHECKED, 0);
            g_updating_ui = false;
            set_status_text(L"At least one onboard profile must stay enabled.", L"Onboard OK");
            return;
        }
    }

    if (g_profile_dirty) flush_profile_save_now();

    G502Directory next_dir = g_dir;
    next_dir.entries[g_viewed_profile].enabled = want_on;
    g_dir = next_dir;
    refresh_header_and_profile_buttons();

    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) return;
    cmd->type = CMD_SAVE_DIRECTORY;
    cmd->dir  = next_dir;
    dispatch_cmd(cmd, L"Saving enabled profile list to mouse flash...");
}

static void handle_dpi_checkbox_click(int row)
{
    if (!g_connected || (size_t)g_viewed_profile >= g_profile_count) return;
    bool want_on = (SendMessageW(g_ctl_dpi_chk[row], BM_GETCHECK, 0, 0) == BST_CHECKED);

    if (!want_on) {
        int on_count = 0;
        for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
            if (SendMessageW(g_ctl_dpi_chk[i], BM_GETCHECK, 0, 0) == BST_CHECKED) on_count++;
        }
        if (on_count == 0) {
            g_updating_ui = true;
            SendMessageW(g_ctl_dpi_chk[row], BM_SETCHECK, BST_CHECKED, 0);
            g_updating_ui = false;
            set_status_text(L"At least one DPI stage must stay enabled.", L"Onboard OK");
            return;
        }
    } else {
        /* Give newly enabled stage a sensible default DPI if blank. */
        wchar_t cur[16];
        GetWindowTextW(g_ctl_dpi_edit[row], cur, 16);
        if (_wtoi(cur) <= 0) {
            static const int DEFAULTS[5] = { 400, 800, 1600, 3200, 6400 };
            wchar_t num[16];
            _snwprintf(num, 16, L"%d", DEFAULTS[row]);
            g_updating_ui = true;
            SetWindowTextW(g_ctl_dpi_edit[row], num);
            g_updating_ui = false;
        }
    }

    save_profile_immediately();
    refresh_editor_controls(true);
}

static void handle_dpi_radio_click(int row, bool is_shift)
{
    if (!g_connected || (size_t)g_viewed_profile >= g_profile_count) return;
    if (SendMessageW(g_ctl_dpi_chk[row], BM_GETCHECK, 0, 0) != BST_CHECKED) return;

    g_updating_ui = true;
    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        HWND r = is_shift ? g_ctl_dpi_shift[i] : g_ctl_dpi_def[i];
        SendMessageW(r, BM_SETCHECK, (i == row) ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    g_updating_ui = false;

    save_profile_immediately();
}

static void handle_apply_buttons_all(void)
{
    if (!g_connected || g_profile_count == 0) return;
    if (g_profile_dirty) flush_profile_save_now();

    G502Profile cur;
    read_profile_from_ui(g_viewed_profile, &cur);

    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) return;
    cmd->type = CMD_APPLY_BUTTONS_ALL;
    for (int b = 0; b < 4; b++) {
        memcpy(cmd->btn_bindings[b], cur.buttons[BTN_SLOT_MAP[b]], 4);
    }
    dispatch_cmd(cmd, L"Applying button assignments to all onboard profiles...");
}

static void handle_restore_ini(void)
{
    if (!g_connected || g_profile_count == 0) {
        MessageBoxW(g_hwnd, L"Connect your G502 HERO mouse first.", L"Restore Backup",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }

    char *txt = read_file_text(g_ini_path);
    if (!txt) {
        MessageBoxW(g_hwnd, L"No g502dpi.ini backup file was found yet.", L"Restore Backup",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }

    int ans = MessageBoxW(
        g_hwnd,
        L"Restore all onboard profiles from g502dpi.ini and write them to mouse flash?",
        L"Restore from g502dpi.ini",
        MB_YESNO | MB_ICONQUESTION);
    if (ans != IDYES) {
        free(txt);
        return;
    }

    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) {
        free(txt);
        return;
    }
    cmd->type = CMD_RESTORE_INI;
    cmd->dir  = g_dir;
    memcpy(cmd->all_profiles, g_profiles, sizeof(g_profiles));

    bool ok = g502_ini_apply_profiles(txt, &cmd->dir, cmd->all_profiles, g_profile_count);
    free(txt);
    if (!ok) {
        free(cmd);
        MessageBoxW(g_hwnd, L"g502dpi.ini does not contain any saved profiles.", L"Restore Backup",
                    MB_OK | MB_ICONWARNING);
        return;
    }

    g_profile_dirty = false;
    KillTimer(g_hwnd, TIMER_AUTOSAVE);
    dispatch_cmd(cmd, L"Restoring profiles from g502dpi.ini to mouse flash...");
}

static void handle_reset_rom(void)
{
    if (!g_connected) return;
    int ans = MessageBoxW(
        g_hwnd,
        L"Reset all 5 onboard mouse profiles back to Logitech factory ROM defaults?",
        L"Reset to Factory Profiles",
        MB_YESNO | MB_ICONWARNING);
    if (ans != IDYES) return;

    g_profile_dirty = false;
    KillTimer(g_hwnd, TIMER_AUTOSAVE);

    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
    if (!cmd) return;
    cmd->type = CMD_RESET_ROM;
    dispatch_cmd(cmd, L"Resetting onboard flash to factory ROM profiles...");
}

static void show_main_window(void)
{
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
}

static void hide_to_tray(void)
{
    if (g_profile_dirty) {
        flush_profile_save_now();
    }
    update_tray_icon();
    ShowWindow(g_hwnd, SW_HIDE);
}

static void show_tray_menu(void)
{
    HMENU m = CreatePopupMenu();
    if (!m) return;

    if (g_connected && g_profile_count > 0) {
        for (size_t i = 0; i < g_profile_count; i++) {
            bool enabled = (i < g_dir.count) ? g_dir.entries[i].enabled : true;
            char name_u8[64];
            wchar_t wn[48];
            g502_profile_get_name_utf8(&g_profiles[i], name_u8, sizeof(name_u8));
            if (name_u8[0]) {
                utf8_to_wide(name_u8, wn, 48);
            } else {
                _snwprintf(wn, 48, L"Profile %u", (unsigned)(i + 1));
            }
            wchar_t item[96];
            _snwprintf(item, 96, L"%u: %s (%u DPI)",
                       (unsigned)(i + 1), wn, (unsigned)g_profiles[i].dpi[g_profiles[i].default_dpi_index]);
            UINT flags = MF_STRING;
            if ((int)i == g_active_profile) flags |= MF_CHECKED;
            if (!enabled) flags |= MF_GRAYED;
            AppendMenuW(m, flags, IDM_TRAY_PROF_BASE + i, item);
        }
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    } else {
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"G502 HERO Disconnected");
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }

    AppendMenuW(m, MF_STRING, IDM_TRAY_OPEN, L"Open G502 HERO DPI");
    AppendMenuW(m, MF_STRING, IDM_TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(m, IDM_TRAY_OPEN, FALSE);

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

/* ---------------- Window Creation ---------------- */

static HWND make_ctl(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex_style,
                     int x, int y, int w, int h, HWND parent, int id, HFONT font)
{
    HWND ctl = CreateWindowExW(ex_style, cls, text, WS_CHILD | WS_VISIBLE | style,
                               S(x), S(y), S(w), S(h), parent, (HMENU)(INT_PTR)id, g_hinst, NULL);
    if (ctl && font) {
        SendMessageW(ctl, WM_SETFONT, (WPARAM)font, FALSE);
    }
    return ctl;
}

static void create_controls(HWND hwnd)
{
    /* Classic native menu bar: File | Options */
    g_menu = CreateMenu();
    HMENU m_file = CreatePopupMenu();
    AppendMenuW(m_file, MF_STRING, IDM_FILE_SAVE,        L"&Save Now\tCtrl+S");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_RELOAD,      L"&Reload from Mouse\tF5");
    AppendMenuW(m_file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_file, MF_STRING, IDM_FILE_RESTORE_INI, L"Restore from g502dpi.&ini...");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_RESET_ROM,   L"Reset Mouse to &Factory Profiles...");
    AppendMenuW(m_file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_file, MF_STRING, IDM_FILE_EXIT,        L"E&xit");

    HMENU m_opt = CreatePopupMenu();
    AppendMenuW(m_opt, MF_STRING, IDM_OPT_MIN_TRAY,  L"&Minimize to Tray");
    AppendMenuW(m_opt, MF_STRING, IDM_OPT_AUTOSTART, L"&Start with Windows (Tray)");
    AppendMenuW(m_opt, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_opt, MF_STRING, IDM_OPT_HIDE_TRAY, L"&Hide to Tray Now");

    AppendMenuW(g_menu, MF_POPUP, (UINT_PTR)m_file, L"&File");
    AppendMenuW(g_menu, MF_POPUP, (UINT_PTR)m_opt,  L"&Options");
    SetMenu(hwnd, g_menu);

    /* Top Header */
    g_ctl_header = make_ctl(L"STATIC", L"Searching for wired G502 HERO...",
                            SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, 0,
                            12, 10, 356, 22, hwnd, IDC_HEADER_TEXT, g_font_bold);
    g_ctl_reconnect = make_ctl(L"BUTTON", L"Reconnect", BS_PUSHBUTTON | WS_TABSTOP, 0,
                               376, 9, 80, 24, hwnd, IDC_BTN_RECONNECT, g_font);

    /* Group 1: Onboard Profiles */
    make_ctl(L"BUTTON", L"Onboard Profiles (click to switch)", BS_GROUPBOX, 0,
             12, 38, 444, 88, hwnd, 0, g_font);

    for (int i = 0; i < G502_MAX_PROFILES; i++) {
        wchar_t lbl[16];
        _snwprintf(lbl, 16, L"P%d", i + 1);
        g_ctl_prof_btn[i] = make_ctl(L"BUTTON", lbl,
                                     BS_CHECKBOX | BS_PUSHLIKE | WS_TABSTOP, 0,
                                     22 + i * 85, 58, 81, 26, hwnd,
                                     IDC_PROF_BTN_BASE + i, g_font);
    }

    g_ctl_prof_enabled = make_ctl(L"BUTTON", L"Enabled (Cycle)", BS_AUTOCHECKBOX | WS_TABSTOP, 0,
                                  22, 93, 114, 20, hwnd, IDC_PROF_ENABLED, g_font);
    make_ctl(L"STATIC", L"Name:", SS_LEFT | SS_CENTERIMAGE, 0,
             144, 93, 38, 20, hwnd, 0, g_font);
    g_ctl_prof_name = make_ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE,
                               184, 92, 182, 22, hwnd, IDC_PROF_NAME, g_font);
    SendMessageW(g_ctl_prof_name, EM_SETLIMITTEXT, G502_NAME_MAX_CHARS, 0);

    g_ctl_prof_activate = make_ctl(L"BUTTON", L"Active", BS_PUSHBUTTON | WS_TABSTOP, 0,
                                   372, 91, 74, 24, hwnd, IDC_PROF_ACTIVATE, g_font);

    /* Group 2: DPI Stages */
    make_ctl(L"BUTTON", L"DPI Stages (100 - 25600, step 50)", BS_GROUPBOX, 0,
             12, 132, 444, 184, hwnd, 0, g_font);

    make_ctl(L"STATIC", L"Stage",   SS_LEFT,   0,  24, 150, 56, 16, hwnd, 0, g_font);
    make_ctl(L"STATIC", L"DPI",     SS_LEFT,   0,  90, 150, 76, 16, hwnd, 0, g_font);
    make_ctl(L"STATIC", L"Default", SS_CENTER, 0, 184, 150, 52, 16, hwnd, 0, g_font);
    make_ctl(L"STATIC", L"Shift",   SS_CENTER, 0, 250, 150, 48, 16, hwnd, 0, g_font);
    make_ctl(L"STATIC", L"Live",    SS_CENTER, 0, 326, 150, 74, 16, hwnd, 0, g_font);

    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        int y = 169 + i * 24;
        wchar_t lbl[16];
        _snwprintf(lbl, 16, L"Stage %d", i + 1);
        g_ctl_dpi_chk[i] = make_ctl(L"BUTTON", lbl, BS_AUTOCHECKBOX | WS_TABSTOP, 0,
                                    24, y + 1, 62, 19, hwnd, IDC_DPI_CHK_BASE + i, g_font);
        g_ctl_dpi_edit[i] = make_ctl(L"EDIT", L"", ES_NUMBER | ES_RIGHT | WS_TABSTOP, WS_EX_CLIENTEDGE,
                                     90, y, 76, 21, hwnd, IDC_DPI_EDIT_BASE + i, g_font);
        SendMessageW(g_ctl_dpi_edit[i], EM_SETLIMITTEXT, 5, 0);

        g_ctl_dpi_def[i] = make_ctl(L"BUTTON", L"", BS_RADIOBUTTON | WS_TABSTOP, 0,
                                    202, y + 2, 18, 18, hwnd, IDC_DPI_DEF_BASE + i, g_font);
        g_ctl_dpi_shift[i] = make_ctl(L"BUTTON", L"", BS_RADIOBUTTON | WS_TABSTOP, 0,
                                      266, y + 2, 18, 18, hwnd, IDC_DPI_SHIFT_BASE + i, g_font);
        g_ctl_dpi_use[i] = make_ctl(L"BUTTON", L"Use", BS_PUSHBUTTON | WS_TABSTOP, 0,
                                    326, y - 1, 74, 22, hwnd, IDC_DPI_USE_BASE + i, g_font);
    }

    make_ctl(L"STATIC", L"Polling rate:", SS_LEFT | SS_CENTERIMAGE, 0,
             24, 291, 68, 20, hwnd, 0, g_font);
    g_ctl_polling = make_ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0,
                             96, 290, 126, 120, hwnd, IDC_POLLING_COMBO, g_font);
    for (int i = 0; i < 4; i++) {
        SendMessageW(g_ctl_polling, CB_ADDSTRING, 0, (LPARAM)POLLING_LABELS[i]);
    }
    make_ctl(L"STATIC", L"Edits auto-save to mouse flash", SS_RIGHT | SS_CENTERIMAGE, 0,
             232, 291, 212, 20, hwnd, 0, g_font);

    /* Group 3: Mouse Buttons for Profile & DPI Switching */
    make_ctl(L"BUTTON", L"Mouse Buttons (profile & DPI switching)", BS_GROUPBOX, 0,
             12, 322, 444, 100, hwnd, 0, g_font);

    make_ctl(L"STATIC", L"G9 (Wheel):",  SS_LEFT | SS_CENTERIMAGE, 0,  22, 342, 68, 20, hwnd, 0, g_font);
    g_ctl_btn_combo[0] = make_ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0,
                                  92, 340, 134, 200, hwnd, IDC_BTN_G9_COMBO, g_font);

    make_ctl(L"STATIC", L"G8 (Front):",  SS_LEFT | SS_CENTERIMAGE, 0, 236, 342, 68, 20, hwnd, 0, g_font);
    g_ctl_btn_combo[1] = make_ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0,
                                  306, 340, 140, 200, hwnd, IDC_BTN_G8_COMBO, g_font);

    make_ctl(L"STATIC", L"G7 (Rear):",   SS_LEFT | SS_CENTERIMAGE, 0,  22, 369, 68, 20, hwnd, 0, g_font);
    g_ctl_btn_combo[2] = make_ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0,
                                  92, 367, 134, 200, hwnd, IDC_BTN_G7_COMBO, g_font);

    make_ctl(L"STATIC", L"G6 (Sniper):", SS_LEFT | SS_CENTERIMAGE, 0, 236, 369, 68, 20, hwnd, 0, g_font);
    g_ctl_btn_combo[3] = make_ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0,
                                  306, 367, 140, 200, hwnd, IDC_BTN_G6_COMBO, g_font);

    g_ctl_apply_all = make_ctl(L"BUTTON", L"Apply buttons to all profiles",
                               BS_PUSHBUTTON | WS_TABSTOP, 0,
                               22, 394, 184, 22, hwnd, IDC_BTN_APPLY_ALL, g_font);
    make_ctl(L"STATIC", L"Keeps switching consistent on every slot", SS_LEFT | SS_CENTERIMAGE, 0,
             214, 395, 234, 20, hwnd, 0, g_font);

    /* Bottom Action Bar */
    g_ctl_min_tray = make_ctl(L"BUTTON", L"Minimize to tray", BS_AUTOCHECKBOX | WS_TABSTOP, 0,
                              14, 432, 126, 20, hwnd, IDC_CHK_MIN_TRAY, g_font);
    g_ctl_save_now = make_ctl(L"BUTTON", L"Save Now", BS_PUSHBUTTON | WS_TABSTOP, 0,
                              214, 429, 78, 25, hwnd, IDC_BTN_SAVE_NOW, g_font);
    make_ctl(L"BUTTON", L"Hide to Tray", BS_PUSHBUTTON | WS_TABSTOP, 0,
             298, 429, 86, 25, hwnd, IDC_BTN_HIDE_TRAY, g_font);
    make_ctl(L"BUTTON", L"Exit", BS_PUSHBUTTON | WS_TABSTOP, 0,
             390, 429, 66, 25, hwnd, IDC_BTN_EXIT, g_font);

    /* Classic Status Bar */
    g_ctl_status = CreateWindowExW(0, STATUSCLASSNAMEW, NULL,
                                   WS_CHILD | WS_VISIBLE,
                                   0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_STATUS_BAR, g_hinst, NULL);
    int parts[2] = { S(364), -1 };
    SendMessageW(g_ctl_status, SB_SETPARTS, 2, (LPARAM)parts);
    set_status_text(L"Starting...", L"Waiting");
}

/* ---------------- Main Window Procedure ---------------- */

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_msg_show_existing && g_msg_show_existing != 0) {
        show_main_window();
        return 0;
    }
    if (msg == g_msg_taskbar_created && g_msg_taskbar_created != 0) {
        g_tray_added = false;
        update_tray_icon();
        return 0;
    }

    switch (msg) {
        case WM_CREATE: {
            g_hwnd = hwnd;
            create_controls(hwnd);

            /* Register for USB HID arrival/removal notifications. */
            GUID hid_guid;
            HidD_GetHidGuid(&hid_guid);
            DEV_BROADCAST_DEVICEINTERFACE_W dbi;
            memset(&dbi, 0, sizeof(dbi));
            dbi.dbcc_size       = sizeof(dbi);
            dbi.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
            dbi.dbcc_classguid  = hid_guid;
            g_dev_notify = RegisterDeviceNotificationW(hwnd, &dbi, DEVICE_NOTIFY_WINDOW_HANDLE);

            refresh_all_ui(true);
            request_connect();
            return 0;
        }

        case WM_SIZE: {
            if (g_ctl_status) {
                SendMessageW(g_ctl_status, WM_SIZE, 0, 0);
                RECT rc;
                GetClientRect(hwnd, &rc);
                int parts[2] = { rc.right - S(104), -1 };
                SendMessageW(g_ctl_status, SB_SETPARTS, 2, (LPARAM)parts);
            }
            if (wp == SIZE_MINIMIZED && g_prefs.minimize_to_tray) {
                hide_to_tray();
                return 0;
            }
            return 0;
        }

        case WM_TIMER: {
            if (wp == TIMER_AUTOSAVE) {
                if (g_profile_dirty) {
                    flush_profile_save_now();
                } else {
                    KillTimer(hwnd, TIMER_AUTOSAVE);
                }
                return 0;
            }
            if (wp == TIMER_RECONNECT) {
                KillTimer(hwnd, TIMER_RECONNECT);
                if (!g_connected && !g_closing) {
                    request_connect();
                }
                return 0;
            }
            break;
        }

        case WM_DEVICECHANGE: {
            if (wp == DBT_DEVICEARRIVAL && !g_connected && !g_closing) {
                SetTimer(hwnd, TIMER_RECONNECT, RECONNECT_DELAY_MS, NULL);
            }
            return TRUE;
        }

        case WM_APP_DISCONNECTED: {
            if (g_connected) {
                g_connected = false;
                g_profile_dirty = false;
                KillTimer(hwnd, TIMER_AUTOSAVE);
                refresh_all_ui(false);
                set_status_text(L"G502 HERO disconnected - waiting for USB...", L"Disconnected");
            }
            return 0;
        }

        case WM_APP_HW_EVENT: {
            if (!g_connected || g_profile_count == 0) return 0;
            if (wp == 0) {
                /* Physical profile switch button pressed on mouse (e.g. G9). */
                uint16_t sec = (uint16_t)lp;
                int slot = 0;
                for (size_t i = 0; i < g_dir.count && i < g_profile_count; i++) {
                    if (g_dir.entries[i].sector == sec) {
                        slot = (int)i;
                        break;
                    }
                    if ((sec & 0xFFu) == (i + 1)) {
                        slot = (int)i;
                    }
                }
                g_active_profile = slot;
                g_active_dpi = g_profiles[slot].default_dpi_index;
                if (!g_profile_dirty) {
                    g_viewed_profile = slot;
                    refresh_all_ui(true);
                } else {
                    refresh_header_and_profile_buttons();
                    update_tray_icon();
                }
                wchar_t msg_buf[128];
                _snwprintf(msg_buf, 128, L"Mouse switched to Profile %d (%u DPI)",
                           slot + 1, (unsigned)g_profiles[slot].dpi[g_active_dpi]);
                set_status_text(msg_buf, L"Onboard OK");
            } else if (wp == 1) {
                /* Physical DPI Up / Down / Shift button pressed on mouse. */
                int dpi_idx = (int)lp;
                if (dpi_idx >= 0 && dpi_idx < G502_MAX_DPI_STAGES) {
                    g_active_dpi = dpi_idx;
                    refresh_header_and_profile_buttons();
                    refresh_editor_controls(false);
                    update_tray_icon();
                    uint16_t d = g_profiles[g_active_profile].dpi[dpi_idx];
                    wchar_t msg_buf[128];
                    _snwprintf(msg_buf, 128, L"Mouse DPI changed to Stage %d (%u DPI)",
                               dpi_idx + 1, (unsigned)d);
                    set_status_text(msg_buf, L"Onboard OK");
                }
            }
            return 0;
        }

        case WM_APP_WORKER_DONE: {
            WorkerResult *res = (WorkerResult *)lp;
            if (!res) return 0;
            if (g_busy_count > 0) g_busy_count--;

            bool was_connected = g_connected;
            g_connected = res->connected;
            if (res->connected) {
                snprintf(g_device_name, sizeof(g_device_name), "%s", res->device_name);
                g_dpi_min        = res->dpi_min;
                g_dpi_max        = res->dpi_max;
                g_dpi_step       = res->dpi_step;
                g_using_rom      = res->using_rom;
                g_dir            = res->dir;
                g_profile_count  = res->profile_count;
                g_active_profile = res->active_profile_idx;
                g_active_dpi     = res->active_dpi_idx;

                /* Only overwrite the currently viewed profile's fields if user hasn't made newer edits. */
                bool preserve_viewed = (g_profile_dirty ||
                                        (res->cmd_type == CMD_SAVE_PROFILE && res->edit_gen != g_edit_gen));
                for (size_t i = 0; i < g_profile_count; i++) {
                    if (preserve_viewed && (int)i == g_viewed_profile) continue;
                    g_profiles[i] = res->profiles[i];
                }

                if (!was_connected || (size_t)g_viewed_profile >= g_profile_count) {
                    g_viewed_profile = g_active_profile;
                }

                if (res->wrote_flash || res->cmd_type == CMD_CONNECT) {
                    save_ini_backup();
                }
                bool overwrite_fields = (!preserve_viewed && res->cmd_type != CMD_SAVE_PROFILE);
                refresh_all_ui(overwrite_fields);
                set_status_utf8(res->status_msg,
                                g_busy_count > 0 ? L"Working..."
                                                 : (res->ok ? L"Onboard OK" : L"Error"));
            } else {
                refresh_all_ui(false);
                set_status_utf8(res->status_msg, L"Disconnected");
            }

            free(res);
            return 0;
        }

        case WM_APP_TRAY: {
            if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
                show_main_window();
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_tray_menu();
            }
            return 0;
        }

        case WM_COMMAND: {
            int id   = LOWORD(wp);
            int code = HIWORD(wp);

            if (g_updating_ui) return 0;

            /* Profile selector buttons */
            if (id >= IDC_PROF_BTN_BASE && id < IDC_PROF_BTN_BASE + G502_MAX_PROFILES) {
                handle_profile_button_click(id - IDC_PROF_BTN_BASE);
                return 0;
            }

            /* Tray profile switcher */
            if (id >= IDM_TRAY_PROF_BASE && id < IDM_TRAY_PROF_BASE + G502_MAX_PROFILES) {
                handle_profile_button_click(id - IDM_TRAY_PROF_BASE);
                return 0;
            }

            /* DPI stage checkboxes */
            if (id >= IDC_DPI_CHK_BASE && id < IDC_DPI_CHK_BASE + G502_MAX_DPI_STAGES) {
                handle_dpi_checkbox_click(id - IDC_DPI_CHK_BASE);
                return 0;
            }

            /* DPI text edits */
            if (id >= IDC_DPI_EDIT_BASE && id < IDC_DPI_EDIT_BASE + G502_MAX_DPI_STAGES) {
                if (code == EN_CHANGE) {
                    schedule_autosave();
                } else if (code == EN_KILLFOCUS && g_profile_dirty) {
                    flush_profile_save_now();
                    refresh_editor_controls(true);
                }
                return 0;
            }

            /* Default & Shift DPI radios */
            if (id >= IDC_DPI_DEF_BASE && id < IDC_DPI_DEF_BASE + G502_MAX_DPI_STAGES) {
                handle_dpi_radio_click(id - IDC_DPI_DEF_BASE, false);
                return 0;
            }
            if (id >= IDC_DPI_SHIFT_BASE && id < IDC_DPI_SHIFT_BASE + G502_MAX_DPI_STAGES) {
                handle_dpi_radio_click(id - IDC_DPI_SHIFT_BASE, true);
                return 0;
            }

            /* Live DPI Use buttons */
            if (id >= IDC_DPI_USE_BASE && id < IDC_DPI_USE_BASE + G502_MAX_DPI_STAGES) {
                if (g_profile_dirty) flush_profile_save_now();
                WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
                if (cmd) {
                    cmd->type    = CMD_SELECT_DPI;
                    cmd->dpi_idx = id - IDC_DPI_USE_BASE;
                    dispatch_cmd(cmd, L"Switching active DPI stage...");
                }
                return 0;
            }

            /* Button binding dropdowns */
            if (id >= IDC_BTN_G9_COMBO && id <= IDC_BTN_G6_COMBO && code == CBN_SELCHANGE) {
                save_profile_immediately();
                return 0;
            }

            switch (id) {
                case IDC_BTN_RECONNECT:
                    request_connect();
                    return 0;

                case IDC_PROF_ENABLED:
                    handle_enabled_checkbox_click();
                    return 0;

                case IDC_PROF_NAME:
                    if (code == EN_CHANGE) {
                        schedule_autosave();
                    } else if (code == EN_KILLFOCUS && g_profile_dirty) {
                        flush_profile_save_now();
                    }
                    return 0;

                case IDC_PROF_ACTIVATE: {
                    if (g_profile_dirty) flush_profile_save_now();
                    WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
                    if (cmd) {
                        cmd->type     = CMD_SELECT_PROFILE;
                        cmd->slot_idx = g_viewed_profile;
                        dispatch_cmd(cmd, L"Activating profile on mouse...");
                    }
                    return 0;
                }

                case IDC_POLLING_COMBO:
                    if (code == CBN_SELCHANGE) {
                        save_profile_immediately();
                    }
                    return 0;

                case IDC_BTN_APPLY_ALL:
                    handle_apply_buttons_all();
                    return 0;

                case IDC_CHK_MIN_TRAY:
                    g_prefs.minimize_to_tray =
                        (SendMessageW(g_ctl_min_tray, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    CheckMenuItem(g_menu, IDM_OPT_MIN_TRAY,
                                  MF_BYCOMMAND | (g_prefs.minimize_to_tray ? MF_CHECKED : MF_UNCHECKED));
                    save_ini_backup();
                    return 0;

                case IDC_BTN_SAVE_NOW:
                case IDM_FILE_SAVE:
                    if (g_connected && g_profile_count > 0) {
                        save_profile_immediately();
                        refresh_editor_controls(true);
                    }
                    return 0;

                case IDM_FILE_RELOAD:
                    if (g_connected) {
                        g_profile_dirty = false;
                        KillTimer(hwnd, TIMER_AUTOSAVE);
                        WorkerCmd *cmd = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
                        if (cmd) {
                            cmd->type = CMD_RELOAD;
                            dispatch_cmd(cmd, L"Reloading profiles from mouse...");
                        }
                    } else {
                        request_connect();
                    }
                    return 0;

                case IDM_FILE_RESTORE_INI:
                    handle_restore_ini();
                    return 0;

                case IDM_FILE_RESET_ROM:
                    handle_reset_rom();
                    return 0;

                case IDM_OPT_MIN_TRAY:
                    g_prefs.minimize_to_tray = !g_prefs.minimize_to_tray;
                    refresh_all_ui(false);
                    save_ini_backup();
                    return 0;

                case IDM_OPT_AUTOSTART: {
                    bool next = !is_autostart_enabled();
                    if (set_autostart_enabled(next)) {
                        CheckMenuItem(g_menu, IDM_OPT_AUTOSTART,
                                      MF_BYCOMMAND | (next ? MF_CHECKED : MF_UNCHECKED));
                        set_status_text(next ? L"Enabled Start with Windows (tray)"
                                             : L"Disabled Start with Windows",
                                        g_connected ? L"Onboard OK" : L"Disconnected");
                    }
                    return 0;
                }

                case IDC_BTN_HIDE_TRAY:
                case IDM_OPT_HIDE_TRAY:
                    hide_to_tray();
                    return 0;

                case IDM_TRAY_OPEN:
                    show_main_window();
                    return 0;

                case IDC_BTN_EXIT:
                case IDM_FILE_EXIT:
                case IDM_TRAY_EXIT:
                    SendMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
            }
            break;
        }

        case WM_CLOSE: {
            g_closing = true;
            KillTimer(hwnd, TIMER_AUTOSAVE);
            KillTimer(hwnd, TIMER_RECONNECT);

            /* Guarantee any pending edit is saved to mouse flash before exiting. */
            if (g_connected && g_profile_dirty) {
                set_status_text(L"Flushing final save to mouse flash...", L"Saving...");
                UpdateWindow(hwnd);
                flush_profile_save_now();
            }
            save_ini_backup();

            WorkerCmd *stop = (WorkerCmd *)calloc(1, sizeof(WorkerCmd));
            if (stop) {
                stop->type = CMD_SHUTDOWN;
                worker_enqueue(stop);
            }
            if (g_worker_thread) {
                WaitForSingleObject(g_worker_thread, 8000);
                CloseHandle(g_worker_thread);
                g_worker_thread = NULL;
            }

            remove_tray_icon();
            if (g_dev_notify) {
                UnregisterDeviceNotification(g_dev_notify);
                g_dev_notify = NULL;
            }
            DestroyWindow(hwnd);
            return 0;
        }

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------- Entry Point ---------------- */

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    g_hinst = hInstance;

    if (lpCmdLine && wcsstr(lpCmdLine, L"--tray") != NULL) {
        g_start_hidden = true;
    }

    g_msg_show_existing   = RegisterWindowMessageW(L"G502HeroDPI_ShowExisting");
    g_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    /* Single-instance check so two copies never fight over the USB HID handle. */
    HANDLE inst_mutex = CreateMutexW(NULL, FALSE, MUTEX_INSTANCE_NAME);
    if (inst_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(WND_CLASS_NAME, NULL);
        if (existing) {
            PostMessageW(existing, g_msg_show_existing, 0, 0);
        }
        CloseHandle(inst_mutex);
        return 0;
    }

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC  = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    init_ini_path();
    load_ini_prefs();

    HDC dc = GetDC(NULL);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    if (g_dpi <= 0) g_dpi = 96;
    ReleaseDC(NULL, dc);

    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof(ncm));
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        g_font = CreateFontIndirectW(&ncm.lfMessageFont);
        LOGFONTW bold_lf = ncm.lfMessageFont;
        bold_lf.lfWeight = FW_SEMIBOLD;
        g_font_bold = CreateFontIndirectW(&bold_lf);
    } else {
        g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        g_font_bold = g_font;
    }

    g_app_icon = create_badge_icon(32, L"G5", RGB(24, 90, 160), RGB(255, 255, 255));

    InitializeCriticalSection(&g_worker_cs);
    g_worker_event  = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_worker_thread = CreateThread(NULL, 0, worker_thread_proc, NULL, 0, NULL);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = main_wnd_proc;
    wc.hInstance     = hInstance;
    wc.hIcon         = g_app_icon;
    wc.hIconSm       = g_app_icon;
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_3DFACE + 1);
    wc.lpszClassName = WND_CLASS_NAME;
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc = { 0, 0, S(468), S(484) };
    AdjustWindowRectEx(&rc, style, TRUE, 0);

    HWND hwnd = CreateWindowExW(0, WND_CLASS_NAME, L"G502 HERO DPI", style,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, hInstance, NULL);
    if (!hwnd) {
        if (inst_mutex) CloseHandle(inst_mutex);
        return 1;
    }

    if (g_start_hidden) {
        update_tray_icon();
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_RETURN) {
                HWND foc = GetFocus();
                if (foc == g_ctl_prof_name ||
                    (foc && GetDlgCtrlID(foc) >= IDC_DPI_EDIT_BASE &&
                     GetDlgCtrlID(foc) < IDC_DPI_EDIT_BASE + G502_MAX_DPI_STAGES)) {
                    if (g_connected && g_profile_count > 0) {
                        save_profile_immediately();
                        refresh_editor_controls(true);
                    }
                    continue;
                }
            } else if (msg.wParam == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                SendMessageW(hwnd, WM_COMMAND, IDM_FILE_SAVE, 0);
                continue;
            } else if (msg.wParam == VK_F5) {
                SendMessageW(hwnd, WM_COMMAND, IDM_FILE_RELOAD, 0);
                continue;
            }
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_worker_event) CloseHandle(g_worker_event);
    DeleteCriticalSection(&g_worker_cs);
    if (g_app_icon) DestroyIcon(g_app_icon);
    if (g_font_bold && g_font_bold != g_font) DeleteObject(g_font_bold);
    if (g_font && g_font != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(g_font);
    if (inst_mutex) CloseHandle(inst_mutex);
    return (int)msg.wParam;
}
