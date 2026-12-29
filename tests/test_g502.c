#include "../src/backup_ini.h"
#include "../src/hidpp.h"
#include "../src/onboard.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Real captured G502 HERO (046d:c08b, FW U1 69.00.B0009) ROM sectors (255 bytes each). */
static const char *HEX_ROM_DIR =
    "010101ff010201ff010301ff010401ff010501ffffff553136392e30305f423030303900000000000000000000000000"
    "9001080010000000a001080040000000e001080020000000000100200901000100200902000100200103000100200104"
    "00010120050500010120060600010020260700010120060800000120010900010020010a00000020090b00000000090c"
    "00000000090d00010020010e00010020010f000100200d00010100202e01010100202e02010100200103010100200904"
    "010100200905010100200906010100200d07010100200d0801000120090901000120090a01010000090b01010020090c"
    "01000120090d01010020010e010100";

static const char *HEX_ROM_P1 =
    "010100b0046009800c00190000ffffffff00ffffffffffffffffffffffffffff"
    "80010001800100028001000480010008800100109007ffff9004ffff9003ffff"
    "900affff9002ffff9001ffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffff0300000000001f400000000300000000"
    "001f40000000ffffffffffffffffffffffffffffffffffffffffffffffffff";

static const char *HEX_ROM_P2 =
    "01020090012003400660090000ffffffff00ffffffffffffffffffffffffffff"
    "80010001800100028001000480010008800100109007ffff9004ffff9003ffff"
    "900affff9002ffff9001ffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffff0a00dcff1f4000000000000a00dcff1f"
    "400000000000ffffffffffffffffffffffffffffffffffffffffffffffffff";

static const char *HEX_ROM_P3 =
    "02000060090000000000000000ffffffff00ffffffffffffffffffffffffffff"
    "8001000180010002800100048001000880010010900bffff8002010680020119"
    "900affff9002ffff9001ffffffffffffffffffffffffffffffffffffffffffff"
    "8001000180010002800201178002013d80020317ffffffff8002011b8002011d"
    "800201278002012b8002032bffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffff01ffffff0000000000000001ffffff00"
    "000000000000ffffffffffffffffffffffffffffffffffffffffffffffffff";

static const char *HEX_ROM_P4 =
    "010000800c0000000000000000ffffffff00ffffffffffffffffffffffffffff"
    "80010001800100028001000480010008800100109007ffff9004ffff9003ffff"
    "900affff9002ffff9001ffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffff01ffdc000000000000000001ffdc0000"
    "000000000000ffffffffffffffffffffffffffffffffffffffffffffffffff";

static const char *HEX_ROM_P5 =
    "01000000190000000000000000ffffffff00ffffffffffffffffffffffffffff"
    "80010001800100028001000480010008800100109007ffff9004ffff9003ffff"
    "900affff9002ffff9001ffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffff018000ff00000000000000018000ff00"
    "000000000000ffffffffffffffffffffffffffffffffffffffffffffffffff";

static void hex_to_bytes(const char *hex, uint8_t *out, size_t expected_len)
{
    assert(strlen(hex) == expected_len * 2);
    for (size_t i = 0; i < expected_len; i++) {
        char pair[3] = { hex[2 * i], hex[2 * i + 1], '\0' };
        out[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
}

/* ---------------- Unit Tests: CRC & Flash Format ---------------- */

static void test_crc16(void)
{
    const uint8_t check[] = "123456789";
    assert(g502_crc16(check, 9) == 0x29B1u);

    uint8_t sec[255];
    memset(sec, 0xAB, sizeof(sec));
    g502_sector_seal_crc(sec, sizeof(sec));
    assert(g502_sector_crc_valid(sec, sizeof(sec)));

    sec[42] ^= 0x01u;
    assert(!g502_sector_crc_valid(sec, sizeof(sec)));
    printf("[PASS] test_crc16\n");
}

static void test_rom_decode_and_rmw_preservation(void)
{
    uint8_t rom_dir_raw[255];
    hex_to_bytes(HEX_ROM_DIR, rom_dir_raw, 255);

    /* ROM directory lacks CRC; require_crc=false must succeed. */
    G502Directory dir;
    assert(g502_directory_decode(rom_dir_raw, 255, false, &dir));
    assert(dir.count == 5);
    for (int i = 0; i < 5; i++) {
        assert(dir.entries[i].sector == (uint16_t)(0x0101 + i));
        assert(dir.entries[i].enabled == true);
        assert(dir.entries[i].reserved == 0xFFu);
    }

    /* Decode real Profile 1 */
    uint8_t p1_raw[255];
    hex_to_bytes(HEX_ROM_P1, p1_raw, 255);
    G502Profile p1;
    assert(g502_profile_decode(p1_raw, 255, &p1));
    assert(p1.report_interval_ms == 1);
    assert(p1.default_dpi_index == 1);
    assert(p1.shift_dpi_index == 0);
    assert(p1.dpi[0] == 1200);
    assert(p1.dpi[1] == 2400);
    assert(p1.dpi[2] == 3200);
    assert(p1.dpi[3] == 6400);
    assert(p1.dpi[4] == 0);
    assert(g502_binding_to_action(p1.buttons[G502_BTN_SNIPER_G6]) == G502_ACT_DPI_SHIFT);
    assert(g502_binding_to_action(p1.buttons[G502_BTN_DPI_DN_G7]) == G502_ACT_DPI_DOWN);
    assert(g502_binding_to_action(p1.buttons[G502_BTN_DPI_UP_G8]) == G502_ACT_DPI_UP);
    assert(g502_binding_to_action(p1.buttons[G502_BTN_PROFILE_G9]) == G502_ACT_PROFILE_CYCLE);
    assert(!p1.has_custom_name);

    /* Decode real Profile 3 (has G-Shift table at bytes 96..159 and custom Ctrl+C / Ctrl+V binds!) */
    uint8_t p3_raw[255];
    hex_to_bytes(HEX_ROM_P3, p3_raw, 255);
    G502Profile p3;
    assert(g502_profile_decode(p3_raw, 255, &p3));
    assert(p3.report_interval_ms == 2);
    assert(p3.dpi[0] == 2400);
    assert(g502_binding_to_action(p3.buttons[G502_BTN_SNIPER_G6]) == G502_ACT_CUSTOM);
    assert(g502_binding_to_action(p3.buttons[G502_BTN_DPI_DN_G7]) == G502_ACT_CUSTOM);
    assert(g502_binding_to_action(p3.buttons[G502_BTN_DPI_UP_G8]) == G502_ACT_CUSTOM);
    assert(g502_binding_to_action(p3.buttons[G502_BTN_PROFILE_G9]) == G502_ACT_PROFILE_CYCLE);

    /* Modify DPI, name, and G9 on Profile 3; keep G6/G7/G8 as G502_ACT_CUSTOM. */
    p3.dpi[0] = 800;
    p3.dpi[1] = 1600;
    g502_profile_set_name_utf8(&p3, "FPS Low Sens");
    g502_action_to_binding(G502_ACT_PROFILE_2, p3.buttons[G502_BTN_PROFILE_G9],
                           p3.buttons[G502_BTN_PROFILE_G9]);
    uint8_t kept_g7[4];
    g502_action_to_binding(G502_ACT_CUSTOM, p3.buttons[G502_BTN_DPI_DN_G7], kept_g7);
    assert(memcmp(kept_g7, "\x80\x02\x01\x06", 4) == 0);

    uint8_t encoded[255];
    assert(g502_profile_encode(&p3, encoded, 255));
    assert(g502_sector_crc_valid(encoded, 255));

    /* Verify G-Shift layer (bytes 96..159) and LED blocks (bytes 208..252) survived untouched! */
    assert(memcmp(&encoded[96], &p3_raw[96], 64) == 0);
    assert(memcmp(&encoded[208], &p3_raw[208], 45) == 0);
    /* Verify G7/G8 custom keybinds survived untouched! */
    assert(memcmp(&encoded[32 + 4 * G502_BTN_DPI_DN_G7], &p3_raw[32 + 4 * G502_BTN_DPI_DN_G7], 4) == 0);
    assert(memcmp(&encoded[32 + 4 * G502_BTN_DPI_UP_G8], &p3_raw[32 + 4 * G502_BTN_DPI_UP_G8], 4) == 0);
    /* Verify G9 got 90 0D 00 02 (Profile 2 select) */
    assert(memcmp(&encoded[32 + 4 * G502_BTN_PROFILE_G9], "\x90\x0D\x00\x02", 4) == 0);

    /* Re-decode and check UTF-8 name roundtrip */
    G502Profile p3_back;
    assert(g502_profile_decode(encoded, 255, &p3_back));
    char name[64];
    g502_profile_get_name_utf8(&p3_back, name, sizeof(name));
    assert(strcmp(name, "FPS Low Sens") == 0);
    assert(g502_binding_to_action(p3_back.buttons[G502_BTN_PROFILE_G9]) == G502_ACT_PROFILE_2);

    /* Disabled binding must write 80 00 FF FF (never macro pointer 00 ...) */
    uint8_t dis[4];
    g502_action_to_binding(G502_ACT_DISABLED, p1.buttons[G502_BTN_DPI_UP_G8], dis);
    assert(memcmp(dis, "\x80\x00\xFF\xFF", 4) == 0);
    assert(g502_binding_to_action(dis) == G502_ACT_DISABLED);

    printf("[PASS] test_rom_decode_and_rmw_preservation\n");
}

static void test_dpi_normalization(void)
{
    G502Profile p;
    memset(&p, 0, sizeof(p));
    p.report_interval_ms = 99; /* invalid -> defaults to 1 */
    p.dpi[0] = 0;
    p.dpi[1] = 825;   /* rounds to 850 */
    p.dpi[2] = 0;
    p.dpi[3] = 30000; /* clamps to 25600 */
    p.dpi[4] = 50;    /* clamps to 100 */
    p.default_dpi_index = 3;
    p.shift_dpi_index = 1;
    int active = 3;

    g502_profile_normalize_dpi(&p, &active);
    assert(p.report_interval_ms == 1);
    assert(p.dpi[0] == 850);
    assert(p.dpi[1] == 25600);
    assert(p.dpi[2] == 100);
    assert(p.dpi[3] == 0);
    assert(p.dpi[4] == 0);
    assert(p.default_dpi_index == 1);
    assert(p.shift_dpi_index == 0);
    assert(active == 1);

    /* All zeros fallback */
    memset(p.dpi, 0, sizeof(p.dpi));
    p.default_dpi_index = 4;
    p.shift_dpi_index = 4;
    active = 4;
    g502_profile_normalize_dpi(&p, &active);
    assert(p.dpi[0] == 800);
    assert(g502_profile_dpi_count(&p) == 1);
    assert(p.default_dpi_index == 0);
    assert(p.shift_dpi_index == 0);
    assert(active == 0);

    printf("[PASS] test_dpi_normalization\n");
}

/* ---------------- Stateful Mock G502 HERO HID++ 2.0 Mouse ---------------- */

#define MOCK_Q_CAP 64

typedef struct {
    uint8_t  user_flash[16][255];
    uint8_t  rom_flash[6][255]; /* 0=0x0100, 1..5=0x0101..0x0105 */
    uint8_t  mode;              /* 1=onboard, 2=host */
    uint16_t cur_profile;       /* e.g. 0x0101 or 0x0001 */
    uint8_t  cur_dpi_idx;

    /* Active flash write transaction state */
    bool     write_open;
    uint16_t write_sector;
    uint16_t write_len;
    size_t   write_pos;
    int      write_chunks;
    uint8_t  write_buf[256];

    /* Reply queue */
    uint8_t  rx_q[MOCK_Q_CAP][20];
    int      rx_head;
    int      rx_count;

    /* Fault injection & stats */
    int      commit_count;
    int      profile_switch_count;
    int      mode_switch_count;
    bool     inject_delay_next_memwrite;
    bool     has_delayed_reply;
    uint8_t  delayed_reply[20];
    bool     inject_desync_next_memwrite;
    int      ping_count;
    int64_t  clock_ms;
} MockG502;

static void mock_push_rx(MockG502 *m, const uint8_t rep[20])
{
    assert(m->rx_count < MOCK_Q_CAP);
    int tail = (m->rx_head + m->rx_count) % MOCK_Q_CAP;
    memcpy(m->rx_q[tail], rep, 20);
    m->rx_count++;
}

static void mock_send_reply(MockG502 *m, uint8_t feat, uint8_t fn_sw, const uint8_t *params, size_t len)
{
    uint8_t rep[20] = {0};
    rep[0] = HIDPP_REPORT_LONG;
    rep[1] = HIDPP_DEVICE_CORDED;
    rep[2] = feat;
    rep[3] = fn_sw;
    if (params && len > 0) {
        if (len > 16) len = 16;
        memcpy(&rep[4], params, len);
    }
    mock_push_rx(m, rep);
}

static void mock_send_error(MockG502 *m, uint8_t feat, uint8_t fn_sw, uint8_t err_code)
{
    uint8_t rep[20] = {0};
    rep[0] = HIDPP_REPORT_LONG;
    rep[1] = HIDPP_DEVICE_CORDED;
    rep[2] = 0xFFu;
    rep[3] = feat;
    rep[4] = fn_sw;
    rep[5] = err_code;
    mock_push_rx(m, rep);
}

static void mock_init(MockG502 *m)
{
    memset(m, 0, sizeof(*m));
    /* Brand new mouse: user flash 0x0000..0x000F is all zeros, started in Host mode (like G HUB). */
    hex_to_bytes(HEX_ROM_DIR, m->rom_flash[0], 255);
    hex_to_bytes(HEX_ROM_P1,  m->rom_flash[1], 255);
    hex_to_bytes(HEX_ROM_P2,  m->rom_flash[2], 255);
    hex_to_bytes(HEX_ROM_P3,  m->rom_flash[3], 255);
    hex_to_bytes(HEX_ROM_P4,  m->rom_flash[4], 255);
    hex_to_bytes(HEX_ROM_P5,  m->rom_flash[5], 255);
    m->mode = HIDPP_MODE_HOST;
    m->cur_profile = 0x0101u;
    m->cur_dpi_idx = 1;
}

static bool mock_write_report(void *ctx, const uint8_t *rep, size_t len)
{
    MockG502 *m = (MockG502 *)ctx;
    assert(len == 20 && rep[0] == HIDPP_REPORT_LONG && rep[1] == HIDPP_DEVICE_CORDED);

    uint8_t feat  = rep[2];
    uint8_t fn_sw = rep[3];
    uint8_t fn    = (uint8_t)(fn_sw >> 4);
    const uint8_t *p = &rep[4];

    /* If mouse was holding back a delayed reply, release it on the next incoming frame (ping!). */
    if (m->has_delayed_reply) {
        mock_push_rx(m, m->delayed_reply);
        m->has_delayed_reply = false;
    }

    if (feat == 0) {
        /* Root (0x0000) */
        if (fn == 0) {
            uint16_t fid = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
            uint8_t r[3] = { 0, 0, 0 };
            if (fid == HIDPP_FEAT_DEVICE_NAME)      { r[0] = 4;  r[2] = 0; }
            else if (fid == HIDPP_FEAT_ADJUSTABLE_DPI)   { r[0] = 10; r[2] = 1; }
            else if (fid == HIDPP_FEAT_ONBOARD_PROFILES) { r[0] = 12; r[2] = 0; }
            mock_send_reply(m, feat, fn_sw, r, 3);
        } else if (fn == 1) {
            m->ping_count++;
            uint8_t r[3] = { 4, 2, p[2] };
            mock_send_reply(m, feat, fn_sw, r, 3);
        }
        return true;
    }

    if (feat == 4) {
        /* DeviceName (0x0005) */
        const char *name = "G502 HERO Gaming Mouse";
        size_t nlen = strlen(name);
        if (fn == 0) {
            uint8_t r[1] = { (uint8_t)nlen };
            mock_send_reply(m, feat, fn_sw, r, 1);
        } else if (fn == 1) {
            size_t off = p[0];
            uint8_t r[16] = {0};
            if (off < nlen) {
                size_t take = nlen - off;
                if (take > 16) take = 16;
                memcpy(r, name + off, take);
            }
            mock_send_reply(m, feat, fn_sw, r, 16);
        }
        return true;
    }

    if (feat == 10) {
        /* AdjustableDPI (0x2201) */
        if (fn == 1) {
            /* sensor=0, min=100 (0x0064), step=50 (0xE032), max=25600 (0x6400) */
            uint8_t r[9] = { 0x00, 0x00, 0x64, 0xE0, 0x32, 0x64, 0x00, 0x00, 0x00 };
            mock_send_reply(m, feat, fn_sw, r, sizeof(r));
        }
        return true;
    }

    if (feat == 12) {
        /* OnboardProfiles (0x8100) */
        switch (fn) {
            case 0: {
                /* Real c08b getDescription: 01 02 01 05 05 0B 10 00 FF 0A 01 */
                uint8_t r[11] = { 0x01, 0x02, 0x01, 0x05, 0x05, 0x0B, 0x10, 0x00, 0xFF, 0x0A, 0x01 };
                mock_send_reply(m, feat, fn_sw, r, sizeof(r));
                return true;
            }
            case 1:
                m->mode = p[0];
                m->mode_switch_count++;
                mock_send_reply(m, feat, fn_sw, NULL, 0);
                return true;
            case 2: {
                uint8_t r[1] = { m->mode };
                mock_send_reply(m, feat, fn_sw, r, 1);
                return true;
            }
            case 3: {
                if (m->mode != HIDPP_MODE_ONBOARD) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                m->cur_profile = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
                m->profile_switch_count++;
                /* Simulate real firmware sending echo reply! */
                mock_send_reply(m, feat, fn_sw, NULL, 0);
                mock_send_reply(m, feat, fn_sw, NULL, 0);
                return true;
            }
            case 4: {
                uint8_t r[2] = { (uint8_t)(m->cur_profile >> 8), (uint8_t)(m->cur_profile & 0xFFu) };
                mock_send_reply(m, feat, fn_sw, r, 2);
                return true;
            }
            case 5: {
                uint16_t sec = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
                uint16_t off = (uint16_t)(((uint16_t)p[2] << 8) | p[3]);
                if (off > 255 - 16) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                const uint8_t *src = NULL;
                if (sec < 16) {
                    src = m->user_flash[sec];
                } else if (sec >= 0x0100u && sec <= 0x0105u) {
                    src = m->rom_flash[sec - 0x0100u];
                } else {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                mock_send_reply(m, feat, fn_sw, &src[off], 16);
                return true;
            }
            case 6: {
                uint16_t sec = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
                uint16_t len16 = (uint16_t)(((uint16_t)p[4] << 8) | p[5]);
                if (sec >= 16 || len16 != 255) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                m->write_open   = true;
                m->write_sector = sec;
                m->write_len    = len16;
                m->write_pos    = 0;
                m->write_chunks = 0;
                memset(m->write_buf, 0xFF, sizeof(m->write_buf));
                mock_send_reply(m, feat, fn_sw, NULL, 0);
                return true;
            }
            case 7: {
                if (!m->write_open) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                size_t take = (m->write_pos < 255) ? (255 - m->write_pos) : 0;
                if (take > 16) take = 16;
                memcpy(&m->write_buf[m->write_pos], p, take);
                m->write_pos += take;
                m->write_chunks++;

                uint8_t r[2] = { (uint8_t)(m->write_chunks >> 8), (uint8_t)(m->write_chunks & 0xFFu) };
                if (m->inject_desync_next_memwrite && m->write_chunks == 3) {
                    m->inject_desync_next_memwrite = false;
                    /* Report wrong chunk counter (99) to force full-sector abort & retry! */
                    r[0] = 0;
                    r[1] = 99;
                    mock_send_reply(m, feat, fn_sw, r, 2);
                    return true;
                }
                if (m->inject_delay_next_memwrite && m->write_chunks == 5) {
                    m->inject_delay_next_memwrite = false;
                    /* Hold back reply until next packet (Root ping) arrives! */
                    memset(m->delayed_reply, 0, 20);
                    m->delayed_reply[0] = HIDPP_REPORT_LONG;
                    m->delayed_reply[1] = HIDPP_DEVICE_CORDED;
                    m->delayed_reply[2] = feat;
                    m->delayed_reply[3] = fn_sw;
                    m->delayed_reply[4] = r[0];
                    m->delayed_reply[5] = r[1];
                    m->has_delayed_reply = true;
                    return true;
                }
                mock_send_reply(m, feat, fn_sw, r, 2);
                return true;
            }
            case 8: {
                if (!m->write_open) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                m->write_open = false;
                memcpy(m->user_flash[m->write_sector], m->write_buf, 255);
                m->commit_count++;
                if (!g502_sector_crc_valid(m->write_buf, 255)) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_HARDWARE_ERROR);
                } else {
                    mock_send_reply(m, feat, fn_sw, NULL, 0);
                }
                return true;
            }
            case 11: {
                uint8_t r[1] = { m->cur_dpi_idx };
                mock_send_reply(m, feat, fn_sw, r, 1);
                return true;
            }
            case 12: {
                if (m->mode != HIDPP_MODE_ONBOARD || p[0] > 4) {
                    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_ARGUMENT);
                    return true;
                }
                m->cur_dpi_idx = p[0];
                mock_send_reply(m, feat, fn_sw, NULL, 0);
                return true;
            }
            default:
                mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_FUNC);
                return true;
        }
    }

    mock_send_error(m, feat, fn_sw, HIDPP_ERR_INVALID_FEAT_IDX);
    return true;
}

static int mock_read_report(void *ctx, uint8_t *buf, size_t buf_size, int timeout_ms)
{
    MockG502 *m = (MockG502 *)ctx;
    if (m->rx_count == 0) {
        m->clock_ms += (timeout_ms > 0 ? timeout_ms : 1);
        return 0;
    }
    int copy = (buf_size < 20) ? (int)buf_size : 20;
    memcpy(buf, m->rx_q[m->rx_head], (size_t)copy);
    m->rx_head = (m->rx_head + 1) % MOCK_Q_CAP;
    m->rx_count--;
    return copy;
}

static void mock_drain(void *ctx)
{
    MockG502 *m = (MockG502 *)ctx;
    m->rx_head = 0;
    m->rx_count = 0;
}

static void mock_sleep(void *ctx, int ms)
{
    MockG502 *m = (MockG502 *)ctx;
    m->clock_ms += ms;
}

static int64_t mock_now(void *ctx)
{
    MockG502 *m = (MockG502 *)ctx;
    return m->clock_ms;
}

typedef struct {
    int count;
    uint8_t last_feat;
    uint8_t last_event;
    uint8_t last_p0;
    uint8_t last_p1;
} EventCapture;

static void mock_on_event(void *ctx, uint8_t feat, uint8_t ev, const uint8_t *p, size_t len)
{
    EventCapture *ec = (EventCapture *)ctx;
    ec->count++;
    ec->last_feat = feat;
    ec->last_event = ev;
    ec->last_p0 = len > 0 ? p[0] : 0;
    ec->last_p1 = len > 1 ? p[1] : 0;
}

static void test_protocol_full_lifecycle(void)
{
    MockG502 mock;
    mock_init(&mock);
    EventCapture ec = {0};

    G502Transport io = {
        .ctx           = &mock,
        .write_report  = mock_write_report,
        .read_report   = mock_read_report,
        .drain_replies = mock_drain,
        .sleep_ms      = mock_sleep,
        .now_ms        = mock_now,
        .on_event      = mock_on_event,
        .event_ctx     = &ec
    };

    G502Device dev;
    assert(g502_dev_init(&dev, &io) == G502_OK);
    dev.min_gap_ms = 0;
    dev.commit_wait_ms = 0;

    /* Must have switched from Host Mode to Onboard Mode and loaded all 5 ROM profiles! */
    assert(mock.mode == HIDPP_MODE_ONBOARD);
    assert(dev.using_rom == true);
    assert(dev.profile_count == 5);
    assert(dev.dpi_min == 100 && dev.dpi_max == 25600 && dev.dpi_step == 50);
    assert(strcmp(dev.device_name, "G502 HERO Gaming Mouse") == 0);
    assert(dev.active_profile_idx == 0);
    assert(dev.active_dpi_idx == 1);

    /* Edit Profile 1 DPI & Name -> must initialize user flash 0x0001..0x0005 + dir 0x0000, then write P1! */
    G502Profile edited = dev.profiles[0];
    edited.dpi[0] = 400;
    edited.dpi[1] = 800;
    edited.dpi[2] = 1600;
    edited.dpi[3] = 0;
    edited.dpi[4] = 0;
    edited.default_dpi_index = 1;
    edited.shift_dpi_index = 0;
    g502_profile_set_name_utf8(&edited, "Desktop");

    int dpi_idx = 1;
    bool wrote = false;
    assert(g502_dev_save_profile(&dev, 0, &edited, &dpi_idx, &wrote) == G502_OK);
    assert(wrote == true);
    assert(dev.using_rom == false);
    assert(g502_sector_crc_valid(mock.user_flash[0], 255));
    assert(g502_sector_crc_valid(mock.user_flash[1], 255));
    assert(mock.cur_profile == 0x0001u);
    assert(mock.cur_dpi_idx == 1);

    /* Saving the exact same profile again must perform ZERO flash writes! */
    int commits_before = mock.commit_count;
    wrote = true;
    assert(g502_dev_save_profile(&dev, 0, &edited, &dpi_idx, &wrote) == G502_OK);
    assert(wrote == false);
    assert(mock.commit_count == commits_before);

    /* Inject BOTH a delayed memoryWrite reply (tests ping flush) AND chunk desync (tests full-sector restart)! */
    mock.inject_delay_next_memwrite = true;
    mock.inject_desync_next_memwrite = true;
    int pings_before = mock.ping_count;

    edited.dpi[1] = 1000;
    wrote = false;
    assert(g502_dev_save_profile(&dev, 0, &edited, &dpi_idx, &wrote) == G502_OK);
    assert(wrote == true);
    assert(mock.ping_count > pings_before); /* Ping flush worked! */

    /* Verify flash bytes actually contain 1000 DPI in slot 1 */
    G502Profile verify_p1;
    assert(g502_profile_decode(mock.user_flash[1], 255, &verify_p1));
    assert(verify_p1.dpi[1] == 1000);

    /* Simulate physical G9 button press switching hardware to Profile 3 behind our back,
     * plus injecting an unsolicited HID++ event 0 before the next reply. */
    mock.cur_profile = 0x0003u;
    uint8_t ev_pkt[20] = { HIDPP_REPORT_LONG, HIDPP_DEVICE_CORDED, 12, 0x00, 0x00, 0x03 };
    mock_push_rx(&mock, ev_pkt);

    G502Profile p3_edit = dev.profiles[2];
    p3_edit.dpi[0] = 1600;
    int sw_before = mock.profile_switch_count;
    assert(g502_dev_save_profile(&dev, 2, &p3_edit, NULL, &wrote) == G502_OK);
    assert(wrote == true);
    /* Must have detected hardware was on Profile 3 and reloaded it by bouncing profiles! */
    assert(dev.active_profile_idx == 2);
    assert(mock.profile_switch_count >= sw_before + 2);
    assert(mock.cur_profile == 0x0003u);

    /* Disable profiles 2..5 so only Profile 1 is enabled; verify cannot disable ALL profiles. */
    G502Directory d_all_off = dev.dir;
    for (size_t i = 0; i < d_all_off.count; i++) d_all_off.entries[i].enabled = false;
    assert(g502_dev_save_directory(&dev, &d_all_off, &wrote) == G502_ERR_INVALID);

    G502Directory d_only1 = dev.dir;
    d_only1.entries[0].enabled = true;
    for (size_t i = 1; i < d_only1.count; i++) d_only1.entries[i].enabled = false;
    assert(g502_dev_save_directory(&dev, &d_only1, &wrote) == G502_OK);
    assert(wrote == true);
    /* Since active profile 3 was disabled, mouse must automatically switch to first enabled (Profile 1)! */
    assert(dev.active_profile_idx == 0);
    assert(mock.cur_profile == 0x0001u);

    /* Editing Profile 1 when it's the ONLY enabled profile must reload via Host -> Onboard mode bounce! */
    int mode_sw_before = mock.mode_switch_count;
    edited.dpi[0] = 600;
    assert(g502_dev_save_profile(&dev, 0, &edited, &dpi_idx, &wrote) == G502_OK);
    assert(wrote == true);
    assert(mock.mode_switch_count >= mode_sw_before + 2);
    assert(mock.mode == HIDPP_MODE_ONBOARD);

    /* Factory ROM reset restores all 5 enabled profiles cleanly. */
    assert(g502_dev_reset_to_rom(&dev) == G502_OK);
    assert(dev.using_rom == false);
    assert(dev.dir.entries[4].enabled == true);
    assert(dev.profiles[0].dpi[0] == 1200);
    assert(dev.active_profile_idx == 0);

    printf("[PASS] test_protocol_full_lifecycle\n");
}

static void test_ini_backup_roundtrip(void)
{
    uint8_t p1_raw[255], p3_raw[255];
    hex_to_bytes(HEX_ROM_P1, p1_raw, 255);
    hex_to_bytes(HEX_ROM_P3, p3_raw, 255);

    G502Directory dir;
    g502_directory_init_default(&dir, 5);
    dir.entries[0].enabled = true;
    dir.entries[1].enabled = false;
    dir.entries[2].enabled = true;
    dir.entries[3].enabled = false;
    dir.entries[4].enabled = true;

    G502Profile profs[5];
    for (int i = 0; i < 5; i++) {
        assert(g502_profile_decode((i == 2) ? p3_raw : p1_raw, 255, &profs[i]));
    }
    g502_profile_set_name_utf8(&profs[0], "Work");
    profs[0].dpi[0] = 800;
    profs[0].dpi[1] = 1600;
    profs[0].dpi[2] = 0;
    profs[0].dpi[3] = 0;
    profs[0].dpi[4] = 0;
    profs[0].default_dpi_index = 1;
    profs[0].shift_dpi_index = 0;
    profs[0].report_interval_ms = 2;
    g502_action_to_binding(G502_ACT_PROFILE_NEXT, profs[0].buttons[G502_BTN_PROFILE_G9],
                           profs[0].buttons[G502_BTN_PROFILE_G9]);

    g502_profile_set_name_utf8(&profs[2], "FPS");
    profs[2].dpi[0] = 400;
    profs[2].dpi[1] = 800;
    profs[2].dpi[2] = 0;

    G502AppPrefs prefs_out = { .minimize_to_tray = false };
    char ini[8192];
    size_t n = g502_ini_format(&prefs_out, &dir, profs, 5, ini, sizeof(ini));
    assert(n > 0);

    /* Parse prefs */
    G502AppPrefs prefs_in = { .minimize_to_tray = true };
    g502_ini_parse_prefs(ini, &prefs_in);
    assert(prefs_in.minimize_to_tray == false);

    /* Apply INI onto fresh raw ROM profiles and verify both restored edits AND preserved G-Shift/LEDs */
    G502Directory dir_in;
    g502_directory_init_default(&dir_in, 5);
    G502Profile profs_in[5];
    for (int i = 0; i < 5; i++) {
        assert(g502_profile_decode((i == 2) ? p3_raw : p1_raw, 255, &profs_in[i]));
    }

    assert(g502_ini_apply_profiles(ini, &dir_in, profs_in, 5));
    assert(dir_in.entries[0].enabled == true);
    assert(dir_in.entries[1].enabled == false);
    assert(dir_in.entries[2].enabled == true);
    assert(dir_in.entries[3].enabled == false);
    assert(dir_in.entries[4].enabled == true);

    char name0[64], name2[64];
    g502_profile_get_name_utf8(&profs_in[0], name0, sizeof(name0));
    g502_profile_get_name_utf8(&profs_in[2], name2, sizeof(name2));
    assert(strcmp(name0, "Work") == 0);
    assert(strcmp(name2, "FPS") == 0);
    assert(profs_in[0].dpi[0] == 800 && profs_in[0].dpi[1] == 1600 && profs_in[0].dpi[2] == 0);
    assert(profs_in[0].default_dpi_index == 1 && profs_in[0].shift_dpi_index == 0);
    assert(profs_in[0].report_interval_ms == 2);
    assert(g502_binding_to_action(profs_in[0].buttons[G502_BTN_PROFILE_G9]) == G502_ACT_PROFILE_NEXT);

    uint8_t enc2[255];
    assert(g502_profile_encode(&profs_in[2], enc2, 255));
    /* G-Shift layer & LED blocks of profile 3 remain intact after INI restore! */
    assert(memcmp(&enc2[96], &p3_raw[96], 64) == 0);
    assert(memcmp(&enc2[208], &p3_raw[208], 45) == 0);

    printf("[PASS] test_ini_backup_roundtrip\n");
}

int main(void)
{
    test_crc16();
    test_rom_decode_and_rmw_preservation();
    test_dpi_normalization();
    test_protocol_full_lifecycle();
    test_ini_backup_roundtrip();
    printf("All G502 HERO protocol and flash tests passed!\n");
    return 0;
}
