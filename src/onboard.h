#ifndef G502_ONBOARD_H
#define G502_ONBOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* G502 HERO (USB 046d:c08b) onboard memory constants (HID++ 2.0 feature 0x8100). */
#define G502_VID                    0x046Du
#define G502_PID_HERO               0xC08Bu

#define G502_MAX_PROFILES           5
#define G502_MAX_DPI_STAGES         5
#define G502_BUTTON_SLOTS           16
#define G502_PHYSICAL_BUTTONS       11
#define G502_NAME_MAX_CHARS         24
#define G502_DEFAULT_SECTOR_SIZE    255
#define G502_MAX_SECTOR_SIZE        512

#define G502_SECTOR_USER_DIR        0x0000u
#define G502_SECTOR_ROM_DIR         0x0100u

#define G502_DPI_MIN                100u
#define G502_DPI_MAX                25600u
#define G502_DPI_STEP               50u

/* Physical button slot indices on wired G502 HERO (046d:c08b). */
enum {
    G502_BTN_LEFT        = 0,
    G502_BTN_RIGHT       = 1,
    G502_BTN_MIDDLE      = 2,
    G502_BTN_BACK_G4     = 3,
    G502_BTN_FORWARD_G5  = 4,
    G502_BTN_SNIPER_G6   = 5,
    G502_BTN_DPI_DN_G7   = 6,
    G502_BTN_DPI_UP_G8   = 7,
    G502_BTN_PROFILE_G9  = 8,
    G502_BTN_TILT_RIGHT  = 9,
    G502_BTN_TILT_LEFT   = 10
};

/* Special firmware button function codes (binding byte0 == 0x90). */
enum {
    G502_SPECIAL_NOOP            = 0x00,
    G502_SPECIAL_TILT_LEFT       = 0x01,
    G502_SPECIAL_TILT_RIGHT      = 0x02,
    G502_SPECIAL_DPI_UP          = 0x03,
    G502_SPECIAL_DPI_DOWN        = 0x04,
    G502_SPECIAL_DPI_CYCLE       = 0x05,
    G502_SPECIAL_DPI_DEFAULT     = 0x06,
    G502_SPECIAL_DPI_SHIFT       = 0x07,
    G502_SPECIAL_PROFILE_NEXT    = 0x08,
    G502_SPECIAL_PROFILE_PREV    = 0x09,
    G502_SPECIAL_PROFILE_CYCLE   = 0x0A,
    G502_SPECIAL_GSHIFT          = 0x0B,
    G502_SPECIAL_BATTERY         = 0x0C,
    G502_SPECIAL_PROFILE_SELECT  = 0x0D,
    G502_SPECIAL_MODE_SWITCH     = 0x0E,
    G502_SPECIAL_HOST            = 0x0F,
    G502_SPECIAL_SCROLL_DOWN     = 0x10,
    G502_SPECIAL_SCROLL_UP       = 0x11
};

/* High-level button actions exposed by the UI for G6/G7/G8/G9. */
typedef enum {
    G502_ACT_CUSTOM = 0,       /* Unmodified non-DPI/profile binding (key/macro/mouse/etc.) */
    G502_ACT_PROFILE_CYCLE,    /* 90 0A FF FF */
    G502_ACT_PROFILE_NEXT,     /* 90 08 FF FF */
    G502_ACT_PROFILE_PREV,     /* 90 09 FF FF */
    G502_ACT_PROFILE_1,        /* 90 0D 00 01 */
    G502_ACT_PROFILE_2,        /* 90 0D 00 02 */
    G502_ACT_PROFILE_3,        /* 90 0D 00 03 */
    G502_ACT_PROFILE_4,        /* 90 0D 00 04 */
    G502_ACT_PROFILE_5,        /* 90 0D 00 05 */
    G502_ACT_DPI_UP,           /* 90 03 FF FF */
    G502_ACT_DPI_DOWN,         /* 90 04 FF FF */
    G502_ACT_DPI_CYCLE,        /* 90 05 FF FF */
    G502_ACT_DPI_SHIFT,        /* 90 07 FF FF */
    G502_ACT_DPI_DEFAULT,      /* 90 06 FF FF */
    G502_ACT_DISABLED          /* 80 00 FF FF */
} G502ButtonAction;

typedef struct {
    uint16_t sector;   /* e.g. 0x0001..0x0005 (user) or 0x0101..0x0105 (ROM) */
    bool     enabled;
    uint8_t  reserved; /* byte 3 of entry: 0x00 (libratbag/Solaar) or 0xFF (G HUB/ROM) */
} G502DirEntry;

typedef struct {
    G502DirEntry entries[G502_MAX_PROFILES];
    size_t       count;
    uint8_t      terminator[4]; /* Usually FF FF 00 00 or FF FF FF FF */
    uint8_t      raw[G502_MAX_SECTOR_SIZE];
    size_t       raw_len;
    bool         has_raw;
} G502Directory;

typedef struct {
    uint8_t  report_interval_ms;             /* 1=1000Hz, 2=500Hz, 4=250Hz, 8=125Hz */
    uint8_t  default_dpi_index;              /* 0..4 */
    uint8_t  shift_dpi_index;                /* 0..4 */
    uint16_t dpi[G502_MAX_DPI_STAGES];       /* 0 = unused, else 100..25600 step 50 */
    uint8_t  buttons[G502_BUTTON_SLOTS][4];  /* Normal button bindings (offset 32..95) */
    uint16_t name_utf16[G502_NAME_MAX_CHARS + 1]; /* NUL-terminated UTF-16LE name */
    bool     has_custom_name;                /* false = all 0xFF firmware default name */
    uint8_t  raw[G502_MAX_SECTOR_SIZE];      /* Full verbatim sector for read-modify-write */
    size_t   raw_len;
} G502Profile;

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final XOR). */
uint16_t g502_crc16(const uint8_t *data, size_t len);
bool     g502_sector_crc_valid(const uint8_t *sector, size_t sector_size);
void     g502_sector_seal_crc(uint8_t *sector, size_t sector_size);

/* Clamp and round DPI to valid G502 HERO range [min..max] aligned to step. */
uint16_t g502_clamp_dpi(int dpi, uint16_t min_dpi, uint16_t max_dpi, uint16_t step);

/* Directory encode/decode.
 * If require_crc is true (user directory 0x0000), rejects bad CRC.
 * If require_crc is false (ROM directory 0x0100), parses without CRC validation.
 */
bool g502_directory_decode(const uint8_t *sector, size_t sector_size,
                           bool require_crc, G502Directory *out);
bool g502_directory_encode(const G502Directory *dir, uint8_t *out, size_t sector_size);
void g502_directory_init_default(G502Directory *dir, size_t count);

/* Profile encode/decode (preserves all untouched raw bytes: G-Shift, LEDs, macros, etc.). */
bool g502_profile_decode(const uint8_t *sector, size_t sector_size, G502Profile *out);
bool g502_profile_encode(const G502Profile *prof, uint8_t *out, size_t sector_size);
bool g502_profile_looks_valid(const G502Profile *prof);

/* Pack enabled DPI stages contiguously from index 0 and remap default/shift/active indices.
 * Guarantees at least 1 enabled stage (falls back to 800 DPI if all were 0).
 */
void g502_profile_normalize_dpi(G502Profile *prof, int *active_dpi_index_inout);

/* Count active (non-zero, non-0xFFFF) DPI stages in profile. */
int  g502_profile_dpi_count(const G502Profile *prof);

/* Button binding helpers. */
G502ButtonAction g502_binding_to_action(const uint8_t raw[4]);
void             g502_action_to_binding(G502ButtonAction action, const uint8_t existing[4], uint8_t out[4]);
void             g502_binding_describe(const uint8_t raw[4], char *buf, size_t buf_size);

/* UTF-8 <-> UTF-16LE helpers for profile names (max 24 UTF-16 units). */
void g502_profile_get_name_utf8(const G502Profile *prof, char *out, size_t out_size);
void g502_profile_set_name_utf8(G502Profile *prof, const char *utf8);

#ifdef __cplusplus
}
#endif

#endif /* G502_ONBOARD_H */
