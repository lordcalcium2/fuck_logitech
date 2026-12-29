#ifndef G502_HID_WIN_H
#define G502_HID_WIN_H

#include "hidpp.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct G502WinHid G502WinHid;

typedef void (*G502DisconnectCallback)(void *user_ctx);

/* Open the wired G502 HERO (VID 046D, PID C08B) HID++ collections on Windows.
 * Returns NULL if the mouse is not connected or cannot be opened.
 */
G502WinHid *g502_win_hid_open(G502EventCallback on_event,
                              G502DisconnectCallback on_disconnect,
                              void *cb_ctx,
                              char *err_buf, size_t err_buf_size);

/* Populate a G502Transport vtable backed by this Windows HID connection. */
void g502_win_hid_make_transport(G502WinHid *hid, G502Transport *out);

/* Returns true if the reader thread detected a USB disconnect. */
bool g502_win_hid_is_disconnected(const G502WinHid *hid);

/* Stop reader threads cleanly and close all Windows HID handles. */
void g502_win_hid_close(G502WinHid *hid);

#ifdef __cplusplus
}
#endif

#endif /* G502_HID_WIN_H */
