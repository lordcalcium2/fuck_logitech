#include "hidpp.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Free software IDs avoiding: 0 (event), 1 (Linux kernel), 7 (OpenRGB),
 * 8 (libratbag), B (Solaar), D (G HUB), F (firmware self-enumeration). */
static const uint8_t FREE_SW_IDS[] = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x09, 0x0A, 0x0C, 0x0E };
#define NUM_FREE_SW_IDS (sizeof(FREE_SW_IDS) / sizeof(FREE_SW_IDS[0]))

static void set_error(G502Device *dev, const char *fmt, ...)
{
    if (!dev) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dev->last_error, sizeof(dev->last_error), fmt, ap);
    va_end(ap);
}

static const char *hidpp_err_name(int code)
{
    switch (code) {
        case HIDPP_ERR_UNKNOWN:          return "unknown";
        case HIDPP_ERR_INVALID_ARGUMENT: return "invalid argument";
        case HIDPP_ERR_OUT_OF_RANGE:     return "out of range";
        case HIDPP_ERR_HARDWARE_ERROR:   return "hardware error";
        case HIDPP_ERR_NOT_ALLOWED:      return "not allowed";
        case HIDPP_ERR_INVALID_FEAT_IDX: return "invalid feature";
        case HIDPP_ERR_INVALID_FUNC:     return "invalid function";
        case HIDPP_ERR_BUSY:             return "busy";
        case HIDPP_ERR_UNSUPPORTED:      return "unsupported";
        default:                         return "error";
    }
}

static bool byte_in_list(uint8_t val, const uint8_t *list, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (list[i] == val) return true;
    }
    return false;
}

static void pace_request(G502Device *dev)
{
    if (dev->min_gap_ms <= 0 || !dev->io.now_ms || !dev->io.sleep_ms) return;
    int64_t now = dev->io.now_ms(dev->io.ctx);
    int64_t due = dev->last_rx_ms + dev->min_gap_ms;
    if (due > now) {
        dev->io.sleep_ms(dev->io.ctx, (int)(due - now));
    }
}

static void await_echo(G502Device *dev, uint8_t feat_idx, uint8_t func_sw, int echo_ms)
{
    if (echo_ms <= 0 || !dev->io.now_ms || !dev->io.read_report) return;
    int64_t deadline = dev->io.now_ms(dev->io.ctx) + echo_ms;
    uint8_t buf[HIDPP_LONG_LEN];
    for (;;) {
        int64_t left = deadline - dev->io.now_ms(dev->io.ctx);
        if (left <= 0) return;
        int n = dev->io.read_report(dev->io.ctx, buf, sizeof(buf), (int)left);
        if (n <= 0) return;
        dev->last_rx_ms = dev->io.now_ms(dev->io.ctx);
        if (n >= 5 && (buf[0] == HIDPP_REPORT_SHORT || buf[0] == HIDPP_REPORT_LONG) &&
            buf[1] == dev->device_index) {
            bool is_err = (buf[2] == 0xFFu || buf[2] == 0x8Fu);
            if (!is_err && (buf[3] & 0x0Fu) == 0u) {
                if (dev->io.on_event) {
                    dev->io.on_event(dev->io.event_ctx, buf[2], (uint8_t)(buf[3] >> 4),
                                     &buf[4], (size_t)(n - 4));
                }
                continue;
            }
            if (buf[2] == feat_idx && buf[3] == func_sw) {
                return;
            }
        }
    }
}

G502Status g502_hidpp_request(G502Device *dev, uint8_t feat_idx, uint8_t func_id,
                              const uint8_t *params, size_t params_len,
                              uint8_t reply_out[16],
                              int timeout_ms, int retries, int echo_ms, bool resend)
{
    if (!dev || !dev->io.write_report || !dev->io.read_report || !dev->io.now_ms) {
        return G502_ERR_INVALID;
    }
    if (params_len > 16) {
        return G502_ERR_INVALID;
    }

    uint8_t msg[HIDPP_LONG_LEN];
    memset(msg, 0, sizeof(msg));
    msg[0] = HIDPP_REPORT_LONG;
    msg[1] = dev->device_index;
    msg[2] = feat_idx;
    if (params && params_len > 0) {
        memcpy(&msg[4], params, params_len);
    }

    if (dev->io.drain_replies) {
        dev->io.drain_replies(dev->io.ctx);
    }

    uint8_t sent_func_sw[16];
    size_t sent_count = 0;
    dev->last_hidpp_err = HIDPP_ERR_NONE;

    for (int attempt = 0; attempt <= retries; attempt++) {
        uint8_t sw = FREE_SW_IDS[dev->sw_cursor % NUM_FREE_SW_IDS];
        dev->sw_cursor = (uint8_t)((dev->sw_cursor + 1) % NUM_FREE_SW_IDS);

        uint8_t tx[HIDPP_LONG_LEN];
        if (attempt == 0 || resend) {
            msg[3] = (uint8_t)((func_id << 4) | (sw & 0x0Fu));
            if (sent_count < sizeof(sent_func_sw)) {
                sent_func_sw[sent_count++] = msg[3];
            }
            memcpy(tx, msg, sizeof(tx));
        } else {
            /* Non-repeatable call (e.g. memoryWrite): send a harmless Root ping to flush
             * any delayed reply the mouse is holding back without duplicating the chunk. */
            memset(tx, 0, sizeof(tx));
            tx[0] = HIDPP_REPORT_LONG;
            tx[1] = dev->device_index;
            tx[2] = 0x00u;
            tx[3] = (uint8_t)(0x10u | (sw & 0x0Fu));
            tx[6] = 0x5Au;
        }

        pace_request(dev);
        if (!dev->io.write_report(dev->io.ctx, tx, sizeof(tx))) {
            set_error(dev, "USB HID write failed");
            return G502_ERR_IO;
        }

        int64_t deadline = dev->io.now_ms(dev->io.ctx) + (int64_t)timeout_ms * (attempt + 1);
        bool retry_busy = false;

        for (;;) {
            int64_t left = deadline - dev->io.now_ms(dev->io.ctx);
            if (left <= 0) break;

            uint8_t rx[HIDPP_LONG_LEN];
            int n = dev->io.read_report(dev->io.ctx, rx, sizeof(rx), (int)left);
            if (n < 0) {
                set_error(dev, "Mouse disconnected during HID read");
                return G502_ERR_IO;
            }
            if (n == 0) {
                break; /* Timeout for this attempt */
            }
            dev->last_rx_ms = dev->io.now_ms(dev->io.ctx);

            if (n < 5 || (rx[0] != HIDPP_REPORT_SHORT && rx[0] != HIDPP_REPORT_LONG) ||
                rx[1] != dev->device_index) {
                continue;
            }

            bool is_err = (rx[2] == 0xFFu || rx[2] == 0x8Fu);
            if (!is_err && (rx[3] & 0x0Fu) == 0u) {
                /* Unsolicited notification from mouse (e.g. physical profile/DPI button press). */
                if (dev->io.on_event) {
                    dev->io.on_event(dev->io.event_ctx, rx[2], (uint8_t)(rx[3] >> 4),
                                     &rx[4], (size_t)(n - 4));
                }
                continue;
            }

            if (is_err && rx[3] == feat_idx && byte_in_list(rx[4], sent_func_sw, sent_count)) {
                int code = (n > 5) ? (int)rx[5] : HIDPP_ERR_UNKNOWN;
                dev->last_hidpp_err = code;
                if (code == HIDPP_ERR_BUSY && attempt < retries) {
                    retry_busy = true;
                    break;
                }
                set_error(dev, "HID++ error 0x%02X (%s) feat=%u fn=%u",
                          code, hidpp_err_name(code), (unsigned)feat_idx, (unsigned)func_id);
                return G502_ERR_HIDPP;
            }

            if (!is_err && rx[2] == feat_idx && byte_in_list(rx[3], sent_func_sw, sent_count)) {
                if (reply_out) {
                    memset(reply_out, 0, 16);
                    size_t copy_len = (size_t)(n - 4);
                    if (copy_len > 16) copy_len = 16;
                    memcpy(reply_out, &rx[4], copy_len);
                }
                if (echo_ms > 0) {
                    await_echo(dev, feat_idx, rx[3], echo_ms);
                }
                return G502_OK;
            }
        }

        if (attempt < retries && dev->io.sleep_ms) {
            dev->io.sleep_ms(dev->io.ctx, retry_busy ? 15 : 10);
        }
    }

    set_error(dev, "No reply from mouse (feat=%u fn=%u)", (unsigned)feat_idx, (unsigned)func_id);
    return G502_ERR_TIMEOUT;
}

static G502Status resolve_feature(G502Device *dev, uint16_t feat_id, uint8_t *idx_out)
{
    uint8_t p[2] = { (uint8_t)(feat_id >> 8), (uint8_t)(feat_id & 0xFFu) };
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, 0, 0, p, sizeof(p), r, 60, 5, 0, true);
    if (st != G502_OK) return st;
    *idx_out = r[0];
    return G502_OK;
}

static void probe_device_name(G502Device *dev)
{
    snprintf(dev->device_name, sizeof(dev->device_name), "G502 HERO");
    if (dev->feat_name == 0) return;

    uint8_t r[16];
    if (g502_hidpp_request(dev, dev->feat_name, 0, NULL, 0, r, 60, 3, 0, true) != G502_OK) {
        return;
    }
    size_t len = r[0];
    if (len == 0) return;
    if (len >= sizeof(dev->device_name)) len = sizeof(dev->device_name) - 1;

    char name[64];
    memset(name, 0, sizeof(name));
    size_t off = 0;
    while (off < len) {
        uint8_t p[1] = { (uint8_t)off };
        if (g502_hidpp_request(dev, dev->feat_name, 1, p, 1, r, 60, 3, 0, true) != G502_OK) {
            return;
        }
        size_t chunk = len - off;
        if (chunk > 16) chunk = 16;
        memcpy(&name[off], r, chunk);
        off += chunk;
    }
    name[len] = '\0';
    if (name[0] != '\0') {
        snprintf(dev->device_name, sizeof(dev->device_name), "%s", name);
    }
}

static void probe_dpi_range(G502Device *dev)
{
    dev->dpi_min  = G502_DPI_MIN;
    dev->dpi_max  = G502_DPI_MAX;
    dev->dpi_step = G502_DPI_STEP;
    if (dev->feat_dpi == 0) return;

    uint8_t p[1] = { 0 };
    uint8_t r[16];
    if (g502_hidpp_request(dev, dev->feat_dpi, 1, p, 1, r, 60, 3, 0, true) != G502_OK) {
        return;
    }

    uint16_t min_v = 0xFFFFu;
    uint16_t max_v = 0;
    uint16_t step  = 0;
    for (int i = 1; i + 1 < 16; i += 2) {
        uint16_t v = (uint16_t)(((uint16_t)r[i] << 8) | r[i + 1]);
        if (v == 0) break;
        if ((v >> 13) == 0x07u) {
            if (step == 0) step = (uint16_t)(v & 0x1FFFu);
        } else {
            if (v < min_v) min_v = v;
            if (v > max_v) max_v = v;
        }
    }
    if (min_v <= max_v && min_v >= 50 && max_v <= 50000) {
        dev->dpi_min  = min_v;
        dev->dpi_max  = max_v;
        dev->dpi_step = (step > 0) ? step : G502_DPI_STEP;
    }
}

G502Status g502_dev_get_mode(G502Device *dev, uint8_t *mode_out)
{
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, dev->feat_onboard, 2, NULL, 0, r, 60, 5, 0, true);
    if (st != G502_OK) return st;
    if (mode_out) *mode_out = r[0];
    return G502_OK;
}

G502Status g502_dev_set_mode(G502Device *dev, uint8_t mode)
{
    uint8_t p[1] = { mode };
    return g502_hidpp_request(dev, dev->feat_onboard, 1, p, 1, NULL, 80, 5, 0, true);
}

G502Status g502_dev_get_current_profile(G502Device *dev, uint16_t *sector_out)
{
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, dev->feat_onboard, 4, NULL, 0, r, 60, 5, 0, true);
    if (st != G502_OK) return st;
    if (sector_out) *sector_out = (uint16_t)(((uint16_t)r[0] << 8) | r[1]);
    return G502_OK;
}

G502Status g502_dev_set_current_profile(G502Device *dev, uint16_t sector)
{
    uint8_t p[2] = { (uint8_t)(sector >> 8), (uint8_t)(sector & 0xFFu) };
    return g502_hidpp_request(dev, dev->feat_onboard, 3, p, 2, NULL, 80, 5, 50, true);
}

G502Status g502_dev_get_current_dpi_index(G502Device *dev, int *dpi_idx_out)
{
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, dev->feat_onboard, 11, NULL, 0, r, 60, 5, 0, true);
    if (st != G502_OK) return st;
    if (dpi_idx_out) *dpi_idx_out = (int)r[0];
    return G502_OK;
}

G502Status g502_dev_set_current_dpi_index(G502Device *dev, int dpi_idx)
{
    if (dpi_idx < 0 || dpi_idx >= G502_MAX_DPI_STAGES) return G502_ERR_INVALID;
    uint8_t p[1] = { (uint8_t)dpi_idx };
    return g502_hidpp_request(dev, dev->feat_onboard, 12, p, 1, NULL, 60, 5, 0, true);
}

G502Status g502_dev_get_live_dpi(G502Device *dev, uint16_t *dpi_out)
{
    if (dev->feat_dpi == 0) return G502_ERR_UNSUPPORTED;
    uint8_t p[1] = { 0 };
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, dev->feat_dpi, 2, p, 1, r, 60, 3, 0, true);
    if (st != G502_OK) return st;
    if (dpi_out) *dpi_out = (uint16_t)(((uint16_t)r[1] << 8) | r[2]);
    return G502_OK;
}

static G502Status read_sector_once(G502Device *dev, uint16_t sector, uint8_t *out, size_t size)
{
    if (size < 16 || size > G502_MAX_SECTOR_SIZE) return G502_ERR_INVALID;
    for (size_t off = 0; off < size; off += 16) {
        /* Firmware rejects offset > sector_size - 16, so overlap the final 16-byte chunk. */
        size_t start = off;
        if (start + 16 > size) {
            start = size - 16;
        }
        uint8_t p[4] = {
            (uint8_t)(sector >> 8), (uint8_t)(sector & 0xFFu),
            (uint8_t)(start >> 8),  (uint8_t)(start & 0xFFu)
        };
        uint8_t r[16];
        G502Status st = g502_hidpp_request(dev, dev->feat_onboard, 5, p, sizeof(p), r, 60, 6, 0, true);
        if (st != G502_OK) return st;
        memcpy(&out[start], r, 16);
    }
    return G502_OK;
}

G502Status g502_dev_read_sector(G502Device *dev, uint16_t sector, uint8_t *out, size_t size, bool verify)
{
    G502Status st = read_sector_once(dev, sector, out, size);
    if (st != G502_OK || !verify) return st;

    uint8_t again[G502_MAX_SECTOR_SIZE];
    for (int i = 0; i < 4; i++) {
        st = read_sector_once(dev, sector, again, size);
        if (st != G502_OK) return st;
        if (memcmp(out, again, size) == 0) {
            return G502_OK;
        }
        memcpy(out, again, size);
    }
    set_error(dev, "Unstable read on sector 0x%04X", (unsigned)sector);
    return G502_ERR_VERIFY;
}

static G502Status write_sector_once(G502Device *dev, uint16_t sector, const uint8_t *data, size_t size)
{
    uint8_t addr_p[6] = {
        (uint8_t)(sector >> 8), (uint8_t)(sector & 0xFFu),
        0x00u, 0x00u,
        (uint8_t)(size >> 8),   (uint8_t)(size & 0xFFu)
    };
    G502Status st = g502_hidpp_request(dev, dev->feat_onboard, 6, addr_p, sizeof(addr_p),
                                       NULL, 80, 5, 0, true);
    if (st != G502_OK) return st;

    int chunks = 0;
    for (size_t off = 0; off < size; off += 16) {
        uint8_t chunk[16];
        memset(chunk, 0xFF, sizeof(chunk));
        size_t take = size - off;
        if (take > 16) take = 16;
        memcpy(chunk, &data[off], take);

        uint8_t r[16];
        /* Never retransmit fn 7 (memoryWrite): firmware would append twice and corrupt offset. */
        st = g502_hidpp_request(dev, dev->feat_onboard, 7, chunk, sizeof(chunk),
                                r, 60, 5, 0, false);
        if (st != G502_OK) return st;

        chunks++;
        int reported = ((int)r[0] << 8) | (int)r[1];
        if (reported != 0 && reported != chunks) {
            set_error(dev, "Flash write desync on sector 0x%04X (got chunk %d, expected %d)",
                      (unsigned)sector, reported, chunks);
            return G502_ERR_DESYNC;
        }
    }

    /* memoryWriteEnd commits RAM buffer to flash (~200-250ms). */
    return g502_hidpp_request(dev, dev->feat_onboard, 8, NULL, 0, NULL, 600, 2, 50, true);
}

static G502Status wait_for_flash_commit(G502Device *dev)
{
    if (dev->commit_wait_ms > 0 && dev->io.sleep_ms) {
        dev->io.sleep_ms(dev->io.ctx, dev->commit_wait_ms);
    }
    return g502_hidpp_request(dev, dev->feat_onboard, 2, NULL, 0, NULL, 100, 10, 0, true);
}

G502Status g502_dev_write_sector(G502Device *dev, uint16_t sector, const uint8_t *data, size_t size)
{
    if (!dev || !data) return G502_ERR_INVALID;
    if (sector >= G502_SECTOR_ROM_DIR || sector >= dev->info.sector_count) {
        set_error(dev, "Refusing to write non-writable sector 0x%04X", (unsigned)sector);
        return G502_ERR_INVALID;
    }
    if (size != dev->info.sector_size) {
        set_error(dev, "Sector size mismatch (%u != %u)",
                  (unsigned)size, (unsigned)dev->info.sector_size);
        return G502_ERR_INVALID;
    }
    if (!g502_sector_crc_valid(data, size)) {
        set_error(dev, "Refusing to write sector 0x%04X with invalid CRC", (unsigned)sector);
        return G502_ERR_INVALID;
    }

    uint8_t readback[G502_MAX_SECTOR_SIZE];
    const int max_attempts = 6;
    for (int attempt = 0; attempt < max_attempts; attempt++) {
        G502Status st = write_sector_once(dev, sector, data, size);
        if (st == G502_OK) {
            st = wait_for_flash_commit(dev);
        }
        if (st == G502_OK) {
            st = g502_dev_read_sector(dev, sector, readback, size, false);
            if (st == G502_OK && memcmp(readback, data, size) == 0) {
                return G502_OK;
            }
            if (st == G502_OK) {
                st = g502_dev_read_sector(dev, sector, readback, size, true);
                if (st == G502_OK && memcmp(readback, data, size) == 0) {
                    return G502_OK;
                }
            }
            st = G502_ERR_VERIFY;
        }

        if (st == G502_ERR_IO) {
            return st;
        }
        if (st == G502_ERR_HIDPP &&
            dev->last_hidpp_err != HIDPP_ERR_BUSY &&
            dev->last_hidpp_err != HIDPP_ERR_INVALID_ARGUMENT) {
            return st;
        }

        if (attempt + 1 < max_attempts && dev->io.sleep_ms && dev->commit_wait_ms > 0) {
            dev->io.sleep_ms(dev->io.ctx, 200 * (attempt + 1));
        }
    }

    set_error(dev, "Failed to verify flash write to sector 0x%04X after %d attempts",
              (unsigned)sector, max_attempts);
    return G502_ERR_VERIFY;
}

int g502_dev_sector_to_slot(const G502Device *dev, uint16_t sector)
{
    if (!dev || dev->profile_count == 0) return 0;
    for (size_t i = 0; i < dev->dir.count && i < dev->profile_count; i++) {
        if (dev->dir.entries[i].sector == sector) {
            return (int)i;
        }
    }
    /* Match by 1-based page number if switching between ROM and user space. */
    uint8_t page = (uint8_t)(sector & 0xFFu);
    if (page >= 1 && page <= dev->profile_count) {
        return (int)(page - 1);
    }
    return 0;
}

G502Status g502_dev_load_all(G502Device *dev)
{
    size_t sz = dev->info.sector_size;
    uint8_t buf[G502_MAX_SECTOR_SIZE];

    G502Status st = g502_dev_read_sector(dev, G502_SECTOR_USER_DIR, buf, sz, false);
    if (st != G502_OK) return st;

    if (g502_directory_decode(buf, sz, true, &dev->dir)) {
        dev->using_rom = false;
    } else {
        st = g502_dev_read_sector(dev, G502_SECTOR_ROM_DIR, buf, sz, false);
        if (st != G502_OK) return st;
        if (!g502_directory_decode(buf, sz, false, &dev->dir)) {
            set_error(dev, "Could not decode mouse profile directory");
            return G502_ERR_UNSUPPORTED;
        }
        dev->using_rom = true;
    }

    size_t count = dev->dir.count;
    if (count > dev->info.profile_count) count = dev->info.profile_count;
    if (count > G502_MAX_PROFILES) count = G502_MAX_PROFILES;
    dev->profile_count = count;

    for (size_t i = 0; i < count; i++) {
        uint16_t sec = dev->dir.entries[i].sector;
        st = g502_dev_read_sector(dev, sec, buf, sz, false);
        if (st != G502_OK) return st;

        bool ok = g502_profile_decode(buf, sz, &dev->profiles[i]);
        if (!dev->using_rom && (!ok || !g502_profile_looks_valid(&dev->profiles[i]))) {
            /* Invalid user profile falls back to ROM profile just like firmware. */
            uint16_t rom_sec = (uint16_t)(G502_SECTOR_ROM_DIR +
                ((i < dev->info.rom_profile_count) ? (i + 1) : 1));
            if (g502_dev_read_sector(dev, rom_sec, buf, sz, false) == G502_OK) {
                g502_sector_seal_crc(buf, sz);
                g502_profile_decode(buf, sz, &dev->profiles[i]);
            }
        }
    }

    uint16_t cur_sec = 0;
    st = g502_dev_get_current_profile(dev, &cur_sec);
    if (st != G502_OK) return st;
    dev->active_profile_idx = g502_dev_sector_to_slot(dev, cur_sec);

    int dpi_idx = 0;
    if (g502_dev_get_current_dpi_index(dev, &dpi_idx) == G502_OK &&
        dpi_idx >= 0 && dpi_idx < G502_MAX_DPI_STAGES) {
        dev->active_dpi_idx = dpi_idx;
    } else {
        dev->active_dpi_idx = dev->profiles[dev->active_profile_idx].default_dpi_index;
    }

    return G502_OK;
}

G502Status g502_dev_init(G502Device *dev, const G502Transport *io)
{
    if (!dev || !io) return G502_ERR_INVALID;
    memset(dev, 0, sizeof(*dev));
    dev->io = *io;
    dev->device_index   = HIDPP_DEVICE_CORDED;
    dev->min_gap_ms     = 2;
    dev->commit_wait_ms = 200;
    dev->dpi_min        = G502_DPI_MIN;
    dev->dpi_max        = G502_DPI_MAX;
    dev->dpi_step       = G502_DPI_STEP;

    /* 1. Ping Root (0x0000 fn 1) to verify HID++ 2.0 responsiveness. */
    uint8_t ping_p[3] = { 0x00u, 0x00u, 0x5Au };
    uint8_t r[16];
    G502Status st = g502_hidpp_request(dev, 0, 1, ping_p, sizeof(ping_p), r, 80, 5, 0, true);
    if (st != G502_OK) return st;
    dev->proto_major = r[0];
    dev->proto_minor = r[1];

    /* 2. Resolve features dynamically via Root.getFeature. */
    st = resolve_feature(dev, HIDPP_FEAT_ONBOARD_PROFILES, &dev->feat_onboard);
    if (st != G502_OK) return st;
    if (dev->feat_onboard == 0) {
        set_error(dev, "Mouse does not support HID++ Onboard Profiles (0x8100)");
        return G502_ERR_UNSUPPORTED;
    }
    (void)resolve_feature(dev, HIDPP_FEAT_ADJUSTABLE_DPI, &dev->feat_dpi);
    (void)resolve_feature(dev, HIDPP_FEAT_DEVICE_NAME, &dev->feat_name);

    /* 3. Query Onboard Profiles description (0x8100 fn 0). */
    st = g502_hidpp_request(dev, dev->feat_onboard, 0, NULL, 0, r, 80, 5, 0, true);
    if (st != G502_OK) return st;
    dev->info.memory_model      = r[0];
    dev->info.profile_format    = r[1];
    dev->info.macro_format      = r[2];
    dev->info.profile_count     = r[3];
    dev->info.rom_profile_count = r[4];
    dev->info.button_count      = r[5];
    dev->info.sector_count      = r[6];
    dev->info.sector_size       = (uint16_t)(((uint16_t)r[7] << 8) | r[8]);
    dev->info.mech_layout       = r[9];
    dev->info.various_info      = r[10];

    if (dev->info.memory_model != 1 ||
        dev->info.sector_size < 255 || dev->info.sector_size > G502_MAX_SECTOR_SIZE ||
        dev->info.profile_count == 0 || dev->info.profile_count > G502_MAX_PROFILES) {
        set_error(dev, "Unsupported onboard memory format (model=%u size=%u profiles=%u)",
                  (unsigned)dev->info.memory_model,
                  (unsigned)dev->info.sector_size,
                  (unsigned)dev->info.profile_count);
        return G502_ERR_UNSUPPORTED;
    }

    probe_device_name(dev);
    probe_dpi_range(dev);

    /* 4. Ensure mouse is in Onboard Mode (not Host Mode from G HUB). */
    uint8_t mode = 0;
    st = g502_dev_get_mode(dev, &mode);
    if (st != G502_OK) return st;
    if (mode != HIDPP_MODE_ONBOARD) {
        st = g502_dev_set_mode(dev, HIDPP_MODE_ONBOARD);
        if (st != G502_OK) return st;
    }

    /* 5. Load directory, profiles, active slot, and active DPI index. */
    return g502_dev_load_all(dev);
}

G502Status g502_dev_ensure_user_flash(G502Device *dev)
{
    if (!dev->using_rom) return G502_OK;

    uint16_t live_sec = 0;
    if (g502_dev_get_current_profile(dev, &live_sec) == G502_OK) {
        dev->active_profile_idx = g502_dev_sector_to_slot(dev, live_sec);
    }

    size_t sz = dev->info.sector_size;
    uint8_t buf[G502_MAX_SECTOR_SIZE];

    /* Copy factory ROM profiles into writable user sectors 0x0001..count first. */
    for (size_t i = 0; i < dev->profile_count; i++) {
        uint16_t user_sec = (uint16_t)(i + 1);
        memcpy(buf, dev->profiles[i].raw, sz);
        g502_sector_seal_crc(buf, sz);
        G502Status st = g502_dev_write_sector(dev, user_sec, buf, sz);
        if (st != G502_OK) return st;
        g502_profile_decode(buf, sz, &dev->profiles[i]);
    }

    /* Write user directory 0x0000 last so an interrupted init leaves ROM active. */
    G502Directory udir;
    memset(&udir, 0, sizeof(udir));
    udir.count = dev->profile_count;
    udir.terminator[0] = 0xFFu;
    udir.terminator[1] = 0xFFu;
    udir.terminator[2] = 0xFFu;
    udir.terminator[3] = 0xFFu;
    for (size_t i = 0; i < dev->profile_count; i++) {
        udir.entries[i].sector   = (uint16_t)(i + 1);
        udir.entries[i].enabled  = dev->dir.entries[i].enabled;
        udir.entries[i].reserved = 0xFFu;
    }
    if (!g502_directory_encode(&udir, buf, sz)) {
        return G502_ERR_INVALID;
    }
    G502Status st = g502_dev_write_sector(dev, G502_SECTOR_USER_DIR, buf, sz);
    if (st != G502_OK) return st;

    g502_directory_decode(buf, sz, true, &dev->dir);
    dev->using_rom = false;

    uint16_t target_sec = dev->dir.entries[dev->active_profile_idx].sector;
    st = g502_dev_set_current_profile(dev, target_sec);
    return st;
}

G502Status g502_dev_reload_active_profile(G502Device *dev, int desired_dpi_idx)
{
    uint16_t current = dev->dir.entries[dev->active_profile_idx].sector;

    /* Find another enabled sector to bounce through so firmware reloads active flash sector. */
    uint16_t other = 0;
    for (size_t i = 0; i < dev->dir.count && i < dev->profile_count; i++) {
        if ((int)i != dev->active_profile_idx && dev->dir.entries[i].enabled) {
            other = dev->dir.entries[i].sector;
            break;
        }
    }

    G502Status st;
    if (other != 0) {
        st = g502_dev_set_current_profile(dev, other);
        if (st != G502_OK) return st;
        st = g502_dev_set_current_profile(dev, current);
        if (st != G502_OK) return st;
    } else {
        st = g502_dev_set_mode(dev, HIDPP_MODE_HOST);
        if (st != G502_OK) return st;
        st = g502_dev_set_mode(dev, HIDPP_MODE_ONBOARD);
        if (st != G502_OK) return st;
    }

    int count = g502_profile_dpi_count(&dev->profiles[dev->active_profile_idx]);
    if (desired_dpi_idx < 0 || desired_dpi_idx >= count) {
        desired_dpi_idx = dev->profiles[dev->active_profile_idx].default_dpi_index;
    }
    if (desired_dpi_idx >= 0 && desired_dpi_idx < count) {
        st = g502_dev_set_current_dpi_index(dev, desired_dpi_idx);
        if (st == G502_OK) {
            dev->active_dpi_idx = desired_dpi_idx;
        }
        return st;
    }
    return G502_OK;
}

G502Status g502_dev_save_profile(G502Device *dev, int slot_idx, const G502Profile *prof,
                                 int *active_dpi_inout, bool *actually_wrote_out)
{
    if (actually_wrote_out) *actually_wrote_out = false;
    if (!dev || !prof || slot_idx < 0 || (size_t)slot_idx >= dev->profile_count) {
        return G502_ERR_INVALID;
    }

    G502Status st = g502_dev_ensure_user_flash(dev);
    if (st != G502_OK) return st;

    /* Sync active profile from hardware in case user pressed physical G9 profile-cycle button. */
    uint16_t live_sec = 0;
    if (g502_dev_get_current_profile(dev, &live_sec) == G502_OK) {
        dev->active_profile_idx = g502_dev_sector_to_slot(dev, live_sec);
    }

    G502Profile norm = *prof;
    int desired_dpi = active_dpi_inout ? *active_dpi_inout : dev->active_dpi_idx;
    g502_profile_normalize_dpi(&norm, (slot_idx == dev->active_profile_idx) ? &desired_dpi : NULL);
    /* Clamp against device's probed range as well. */
    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        if (norm.dpi[i] != 0) {
            norm.dpi[i] = g502_clamp_dpi((int)norm.dpi[i], dev->dpi_min, dev->dpi_max, dev->dpi_step);
        }
    }

    size_t sz = dev->info.sector_size;
    uint8_t encoded[G502_MAX_SECTOR_SIZE];
    if (!g502_profile_encode(&norm, encoded, sz)) {
        return G502_ERR_INVALID;
    }

    /* Skip flash write if nothing actually changed (saves flash write cycles). */
    if (dev->profiles[slot_idx].raw_len == sz &&
        memcmp(dev->profiles[slot_idx].raw, encoded, sz) == 0) {
        if (active_dpi_inout) *active_dpi_inout = desired_dpi;
        return G502_OK;
    }

    uint16_t sector = dev->dir.entries[slot_idx].sector;
    st = g502_dev_write_sector(dev, sector, encoded, sz);
    if (st != G502_OK) return st;

    g502_profile_decode(encoded, sz, &dev->profiles[slot_idx]);
    if (actually_wrote_out) *actually_wrote_out = true;

    if (slot_idx == dev->active_profile_idx) {
        st = g502_dev_reload_active_profile(dev, desired_dpi);
        if (st != G502_OK) return st;
        if (active_dpi_inout) *active_dpi_inout = dev->active_dpi_idx;
    }
    return G502_OK;
}

G502Status g502_dev_save_directory(G502Device *dev, const G502Directory *dir,
                                   bool *actually_wrote_out)
{
    if (actually_wrote_out) *actually_wrote_out = false;
    if (!dev || !dir || dir->count == 0 || dir->count > dev->profile_count) {
        return G502_ERR_INVALID;
    }

    /* Enforce at least one enabled profile so the mouse is never left without a valid profile. */
    int first_enabled = -1;
    for (size_t i = 0; i < dir->count; i++) {
        if (dir->entries[i].enabled) {
            first_enabled = (int)i;
            break;
        }
    }
    if (first_enabled < 0) {
        set_error(dev, "At least one profile must stay enabled");
        return G502_ERR_INVALID;
    }

    G502Status st = g502_dev_ensure_user_flash(dev);
    if (st != G502_OK) return st;

    /* Copy enabled flags onto the authoritative user directory structure. */
    G502Directory updated = dev->dir;
    for (size_t i = 0; i < updated.count && i < dir->count; i++) {
        updated.entries[i].enabled = dir->entries[i].enabled;
    }

    size_t sz = dev->info.sector_size;
    uint8_t encoded[G502_MAX_SECTOR_SIZE];
    if (!g502_directory_encode(&updated, encoded, sz)) {
        return G502_ERR_INVALID;
    }

    if (dev->dir.has_raw && dev->dir.raw_len == sz &&
        memcmp(dev->dir.raw, encoded, sz) == 0) {
        return G502_OK;
    }

    st = g502_dev_write_sector(dev, G502_SECTOR_USER_DIR, encoded, sz);
    if (st != G502_OK) return st;

    g502_directory_decode(encoded, sz, true, &dev->dir);
    if (actually_wrote_out) *actually_wrote_out = true;

    /* Sync live active profile in case user pressed physical G9 profile-cycle button. */
    uint16_t live_sec = 0;
    if (g502_dev_get_current_profile(dev, &live_sec) == G502_OK) {
        dev->active_profile_idx = g502_dev_sector_to_slot(dev, live_sec);
    }

    /* Re-select intended active profile (or first enabled) to avoid firmware index-shift quirk. */
    int target_slot = dev->active_profile_idx;
    if (!dev->dir.entries[target_slot].enabled) {
        target_slot = first_enabled;
    }
    return g502_dev_select_profile(dev, target_slot);
}

G502Status g502_dev_select_profile(G502Device *dev, int slot_idx)
{
    if (!dev || slot_idx < 0 || (size_t)slot_idx >= dev->profile_count) {
        return G502_ERR_INVALID;
    }
    if (!dev->dir.entries[slot_idx].enabled) {
        set_error(dev, "Profile %d is disabled", slot_idx + 1);
        return G502_ERR_INVALID;
    }

    G502Status st = g502_dev_set_current_profile(dev, dev->dir.entries[slot_idx].sector);
    if (st != G502_OK) return st;

    dev->active_profile_idx = slot_idx;
    int dpi_idx = 0;
    if (g502_dev_get_current_dpi_index(dev, &dpi_idx) == G502_OK &&
        dpi_idx >= 0 && dpi_idx < G502_MAX_DPI_STAGES) {
        dev->active_dpi_idx = dpi_idx;
    } else {
        dev->active_dpi_idx = dev->profiles[slot_idx].default_dpi_index;
    }
    return G502_OK;
}

G502Status g502_dev_select_dpi(G502Device *dev, int dpi_idx)
{
    if (!dev) return G502_ERR_INVALID;
    uint16_t live_sec = 0;
    if (g502_dev_get_current_profile(dev, &live_sec) == G502_OK) {
        dev->active_profile_idx = g502_dev_sector_to_slot(dev, live_sec);
    }
    int count = g502_profile_dpi_count(&dev->profiles[dev->active_profile_idx]);
    if (dpi_idx < 0 || dpi_idx >= count) {
        return G502_ERR_INVALID;
    }
    G502Status st = g502_dev_set_current_dpi_index(dev, dpi_idx);
    if (st == G502_OK) {
        dev->active_dpi_idx = dpi_idx;
    }
    return st;
}

G502Status g502_dev_reset_to_rom(G502Device *dev)
{
    if (!dev) return G502_ERR_INVALID;
    size_t sz = dev->info.sector_size;
    uint8_t rom_dir_raw[G502_MAX_SECTOR_SIZE];
    G502Status st = g502_dev_read_sector(dev, G502_SECTOR_ROM_DIR, rom_dir_raw, sz, false);
    if (st != G502_OK) return st;

    G502Directory rom_dir;
    if (!g502_directory_decode(rom_dir_raw, sz, false, &rom_dir)) {
        set_error(dev, "Failed to read factory ROM directory");
        return G502_ERR_UNSUPPORTED;
    }

    size_t count = rom_dir.count;
    if (count > dev->info.profile_count) count = dev->info.profile_count;
    if (count > G502_MAX_PROFILES) count = G502_MAX_PROFILES;

    uint8_t buf[G502_MAX_SECTOR_SIZE];
    for (size_t i = 0; i < count; i++) {
        st = g502_dev_read_sector(dev, rom_dir.entries[i].sector, buf, sz, false);
        if (st != G502_OK) return st;
        g502_sector_seal_crc(buf, sz);
        st = g502_dev_write_sector(dev, (uint16_t)(i + 1), buf, sz);
        if (st != G502_OK) return st;
    }

    G502Directory udir;
    memset(&udir, 0, sizeof(udir));
    udir.count = count;
    udir.terminator[0] = 0xFFu;
    udir.terminator[1] = 0xFFu;
    udir.terminator[2] = 0xFFu;
    udir.terminator[3] = 0xFFu;
    for (size_t i = 0; i < count; i++) {
        udir.entries[i].sector   = (uint16_t)(i + 1);
        udir.entries[i].enabled  = rom_dir.entries[i].enabled;
        udir.entries[i].reserved = 0xFFu;
    }
    if (!g502_directory_encode(&udir, buf, sz)) return G502_ERR_INVALID;
    st = g502_dev_write_sector(dev, G502_SECTOR_USER_DIR, buf, sz);
    if (st != G502_OK) return st;

    st = g502_dev_load_all(dev);
    if (st != G502_OK) return st;
    return g502_dev_select_profile(dev, 0);
}
