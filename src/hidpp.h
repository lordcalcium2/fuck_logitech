#ifndef G502_HIDPP_H
#define G502_HIDPP_H

#include "onboard.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HIDPP_REPORT_SHORT       0x10u
#define HIDPP_REPORT_LONG        0x11u
#define HIDPP_SHORT_LEN          7u
#define HIDPP_LONG_LEN           20u
#define HIDPP_DEVICE_CORDED      0xFFu

/* HID++ 2.0 Feature IDs */
#define HIDPP_FEAT_ROOT             0x0000u
#define HIDPP_FEAT_DEVICE_NAME      0x0005u
#define HIDPP_FEAT_ADJUSTABLE_DPI   0x2201u
#define HIDPP_FEAT_ONBOARD_PROFILES 0x8100u

/* Onboard Profiles modes (0x8100 fn 1/2) */
#define HIDPP_MODE_ONBOARD       1u
#define HIDPP_MODE_HOST          2u

/* HID++ 2.0 Error codes */
#define HIDPP_ERR_NONE              0x00
#define HIDPP_ERR_UNKNOWN           0x01
#define HIDPP_ERR_INVALID_ARGUMENT  0x02
#define HIDPP_ERR_OUT_OF_RANGE      0x03
#define HIDPP_ERR_HARDWARE_ERROR    0x04
#define HIDPP_ERR_NOT_ALLOWED       0x05
#define HIDPP_ERR_INVALID_FEAT_IDX  0x06
#define HIDPP_ERR_INVALID_FUNC      0x07
#define HIDPP_ERR_BUSY              0x08
#define HIDPP_ERR_UNSUPPORTED       0x09

/* Internal return codes (< 0 for transport/protocol failure, >= 0 for success). */
typedef enum {
    G502_OK = 0,
    G502_ERR_IO = -1,
    G502_ERR_TIMEOUT = -2,
    G502_ERR_HIDPP = -3,
    G502_ERR_UNSUPPORTED = -4,
    G502_ERR_VERIFY = -5,
    G502_ERR_DESYNC = -6,
    G502_ERR_INVALID = -7
} G502Status;

typedef void (*G502EventCallback)(void *user_ctx, uint8_t feat_idx, uint8_t event_id,
                                  const uint8_t *params, size_t len);

/* Abstract HID transport interface (implemented by hid_win.c and unit test mocks). */
typedef struct {
    void *ctx;
    bool    (*write_report)(void *ctx, const uint8_t *report, size_t len);
    /* Returns >0 bytes read, 0 on timeout, <0 on disconnect/IO error. */
    int     (*read_report)(void *ctx, uint8_t *buf, size_t buf_size, int timeout_ms);
    void    (*drain_replies)(void *ctx);
    void    (*sleep_ms)(void *ctx, int ms);
    int64_t (*now_ms)(void *ctx);
    G502EventCallback on_event;
    void             *event_ctx;
} G502Transport;

typedef struct {
    uint8_t  memory_model;
    uint8_t  profile_format;
    uint8_t  macro_format;
    uint8_t  profile_count;
    uint8_t  rom_profile_count;
    uint8_t  button_count;
    uint8_t  sector_count;
    uint16_t sector_size;
    uint8_t  mech_layout;
    uint8_t  various_info;
} G502OnboardInfo;

typedef struct {
    G502Transport   io;
    uint8_t         device_index;
    uint8_t         sw_cursor;
    int64_t         last_rx_ms;
    int             min_gap_ms;      /* Default 2 ms (0 in unit tests) */
    int             commit_wait_ms;  /* Default 200 ms (0 in unit tests) */

    uint8_t         proto_major;
    uint8_t         proto_minor;
    uint8_t         feat_onboard;
    uint8_t         feat_dpi;
    uint8_t         feat_name;

    char            device_name[64];
    G502OnboardInfo info;
    uint16_t        dpi_min;
    uint16_t        dpi_max;
    uint16_t        dpi_step;

    bool            using_rom;
    G502Directory   dir;
    G502Profile     profiles[G502_MAX_PROFILES];
    size_t          profile_count;
    int             active_profile_idx; /* 0..profile_count-1 */
    int             active_dpi_idx;     /* 0..4 */

    int             last_hidpp_err;
    char            last_error[160];
} G502Device;

/* Initialize transport defaults and probe the connected G502 HERO.
 * Resolves features, forces Onboard Mode, and loads directory + all profiles.
 */
G502Status g502_dev_init(G502Device *dev, const G502Transport *io);

/* Low-level HID++ 2.0 request (20-byte long report). */
G502Status g502_hidpp_request(G502Device *dev, uint8_t feat_idx, uint8_t func_id,
                              const uint8_t *params, size_t params_len,
                              uint8_t reply_out[16],
                              int timeout_ms, int retries, int echo_ms, bool resend);

/* Feature & mode primitives. */
G502Status g502_dev_get_mode(G502Device *dev, uint8_t *mode_out);
G502Status g502_dev_set_mode(G502Device *dev, uint8_t mode);
G502Status g502_dev_get_current_profile(G502Device *dev, uint16_t *sector_out);
G502Status g502_dev_set_current_profile(G502Device *dev, uint16_t sector);
G502Status g502_dev_get_current_dpi_index(G502Device *dev, int *dpi_idx_out);
G502Status g502_dev_set_current_dpi_index(G502Device *dev, int dpi_idx);
G502Status g502_dev_get_live_dpi(G502Device *dev, uint16_t *dpi_out);

/* Sector read/write with CRC verification and full-sector retry on desync. */
G502Status g502_dev_read_sector(G502Device *dev, uint16_t sector, uint8_t *out, size_t size, bool verify);
G502Status g502_dev_write_sector(G502Device *dev, uint16_t sector, const uint8_t *data, size_t size);

/* High-level profile & directory operations. */
G502Status g502_dev_load_all(G502Device *dev);
G502Status g502_dev_ensure_user_flash(G502Device *dev);
G502Status g502_dev_reload_active_profile(G502Device *dev, int desired_dpi_idx);
G502Status g502_dev_save_profile(G502Device *dev, int slot_idx, const G502Profile *prof,
                                 int *active_dpi_inout, bool *actually_wrote_out);
G502Status g502_dev_save_directory(G502Device *dev, const G502Directory *dir,
                                   bool *actually_wrote_out);
G502Status g502_dev_select_profile(G502Device *dev, int slot_idx);
G502Status g502_dev_select_dpi(G502Device *dev, int dpi_idx);
G502Status g502_dev_reset_to_rom(G502Device *dev);

/* Helper to map a hardware sector (e.g. 0x0002 or 0x0102) to slot index 0..count-1. */
int g502_dev_sector_to_slot(const G502Device *dev, uint16_t sector);

#ifdef __cplusplus
}
#endif

#endif /* G502_HIDPP_H */
