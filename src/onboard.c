#include "onboard.h"

#include <stdio.h>
#include <string.h>

uint16_t g502_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

bool g502_sector_crc_valid(const uint8_t *sector, size_t sector_size)
{
    if (!sector || sector_size < 4 || sector_size > G502_MAX_SECTOR_SIZE) {
        return false;
    }
    uint16_t stored = (uint16_t)(((uint16_t)sector[sector_size - 2] << 8) | sector[sector_size - 1]);
    uint16_t calc   = g502_crc16(sector, sector_size - 2);
    return stored == calc;
}

void g502_sector_seal_crc(uint8_t *sector, size_t sector_size)
{
    if (!sector || sector_size < 4 || sector_size > G502_MAX_SECTOR_SIZE) {
        return;
    }
    uint16_t crc = g502_crc16(sector, sector_size - 2);
    sector[sector_size - 2] = (uint8_t)(crc >> 8);
    sector[sector_size - 1] = (uint8_t)(crc & 0xFFu);
}

uint16_t g502_clamp_dpi(int dpi, uint16_t min_dpi, uint16_t max_dpi, uint16_t step)
{
    if (min_dpi == 0) min_dpi = G502_DPI_MIN;
    if (max_dpi < min_dpi) max_dpi = G502_DPI_MAX;
    if (step == 0) step = G502_DPI_STEP;

    if (dpi <= (int)min_dpi) return min_dpi;
    if (dpi >= (int)max_dpi) return max_dpi;

    int offset = dpi - (int)min_dpi;
    int rounded = ((offset + (int)(step / 2)) / (int)step) * (int)step + (int)min_dpi;
    if (rounded < (int)min_dpi) rounded = (int)min_dpi;
    if (rounded > (int)max_dpi) rounded = (int)max_dpi;
    return (uint16_t)rounded;
}

static bool is_all_byte(const uint8_t *buf, size_t len, uint8_t val)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != val) return false;
    }
    return true;
}

bool g502_directory_decode(const uint8_t *sector, size_t sector_size,
                           bool require_crc, G502Directory *out)
{
    if (!sector || !out || sector_size < 16 || sector_size > G502_MAX_SECTOR_SIZE) {
        return false;
    }
    if (is_all_byte(sector, sector_size - 2, 0x00u) ||
        is_all_byte(sector, sector_size - 2, 0xFFu)) {
        return false;
    }
    if (require_crc && !g502_sector_crc_valid(sector, sector_size)) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->raw, sector, sector_size);
    out->raw_len = sector_size;
    out->has_raw = true;

    bool found_term = false;
    for (size_t off = 0; off + 4 <= sector_size - 2; off += 4) {
        uint16_t sec = (uint16_t)(((uint16_t)sector[off] << 8) | sector[off + 1]);
        if (sec == 0xFFFFu) {
            memcpy(out->terminator, &sector[off], 4);
            found_term = true;
            break;
        }
        if (out->count >= G502_MAX_PROFILES) {
            break;
        }
        out->entries[out->count].sector   = sec;
        out->entries[out->count].enabled  = (sector[off + 2] != 0);
        out->entries[out->count].reserved = sector[off + 3];
        out->count++;
    }

    if (!found_term || out->count == 0) {
        return false;
    }
    return true;
}

void g502_directory_init_default(G502Directory *dir, size_t count)
{
    memset(dir, 0, sizeof(*dir));
    if (count == 0 || count > G502_MAX_PROFILES) {
        count = G502_MAX_PROFILES;
    }
    dir->count = count;
    for (size_t i = 0; i < count; i++) {
        dir->entries[i].sector   = (uint16_t)(i + 1);
        dir->entries[i].enabled  = (i < 3); /* Profiles 1-3 enabled by default */
        dir->entries[i].reserved = 0xFFu;
    }
    dir->terminator[0] = 0xFFu;
    dir->terminator[1] = 0xFFu;
    dir->terminator[2] = 0xFFu;
    dir->terminator[3] = 0xFFu;
    dir->has_raw = false;
    dir->raw_len = 0;
}

bool g502_directory_encode(const G502Directory *dir, uint8_t *out, size_t sector_size)
{
    if (!dir || !out || sector_size < 16 || sector_size > G502_MAX_SECTOR_SIZE) {
        return false;
    }
    if (dir->count == 0 || dir->count > G502_MAX_PROFILES) {
        return false;
    }

    size_t old_end = 0;
    if (dir->has_raw && dir->raw_len == sector_size) {
        memcpy(out, dir->raw, sector_size);
        for (size_t off = 0; off + 4 <= sector_size - 2; off += 4) {
            uint16_t sec = (uint16_t)(((uint16_t)dir->raw[off] << 8) | dir->raw[off + 1]);
            old_end = off + 4;
            if (sec == 0xFFFFu) break;
        }
    } else {
        memset(out, 0xFF, sector_size);
    }

    size_t pos = 0;
    for (size_t i = 0; i < dir->count; i++) {
        out[pos++] = (uint8_t)(dir->entries[i].sector >> 8);
        out[pos++] = (uint8_t)(dir->entries[i].sector & 0xFFu);
        out[pos++] = dir->entries[i].enabled ? 1u : 0u;
        out[pos++] = dir->entries[i].reserved;
    }
    out[pos++] = 0xFFu;
    out[pos++] = 0xFFu;
    out[pos++] = dir->terminator[2];
    out[pos++] = dir->terminator[3];

    for (size_t i = pos; i < old_end && i < sector_size - 2; i++) {
        out[i] = 0xFFu;
    }

    g502_sector_seal_crc(out, sector_size);
    return true;
}

bool g502_profile_decode(const uint8_t *sector, size_t sector_size, G502Profile *out)
{
    if (!sector || !out || sector_size < 255 || sector_size > G502_MAX_SECTOR_SIZE) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->raw, sector, sector_size);
    out->raw_len = sector_size;

    out->report_interval_ms = sector[0];
    out->default_dpi_index  = sector[1];
    out->shift_dpi_index    = sector[2];

    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        uint16_t v = (uint16_t)((uint16_t)sector[3 + 2 * i] | ((uint16_t)sector[4 + 2 * i] << 8));
        out->dpi[i] = (v == 0xFFFFu) ? 0u : v;
    }

    for (int i = 0; i < G502_BUTTON_SLOTS; i++) {
        memcpy(out->buttons[i], &sector[32 + 4 * i], 4);
    }

    const uint8_t *name_raw = &sector[160];
    if (is_all_byte(name_raw, G502_NAME_MAX_CHARS * 2, 0xFFu)) {
        out->has_custom_name = false;
        out->name_utf16[0] = 0;
    } else {
        out->has_custom_name = true;
        for (int i = 0; i < G502_NAME_MAX_CHARS; i++) {
            uint16_t ch = (uint16_t)((uint16_t)name_raw[2 * i] | ((uint16_t)name_raw[2 * i + 1] << 8));
            out->name_utf16[i] = ch;
            if (ch == 0) break;
        }
        out->name_utf16[G502_NAME_MAX_CHARS] = 0;
        if (out->name_utf16[0] == 0) {
            out->has_custom_name = false;
        }
    }

    return true;
}

bool g502_profile_encode(const G502Profile *prof, uint8_t *out, size_t sector_size)
{
    if (!prof || !out || sector_size < 255 || sector_size > G502_MAX_SECTOR_SIZE) {
        return false;
    }

    if (prof->raw_len == sector_size) {
        memcpy(out, prof->raw, sector_size);
    } else {
        memset(out, 0xFF, sector_size);
    }

    out[0] = prof->report_interval_ms;
    out[1] = prof->default_dpi_index;
    out[2] = prof->shift_dpi_index;

    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        uint16_t v = prof->dpi[i];
        out[3 + 2 * i] = (uint8_t)(v & 0xFFu);
        out[4 + 2 * i] = (uint8_t)(v >> 8);
    }

    for (int i = 0; i < G502_BUTTON_SLOTS; i++) {
        memcpy(&out[32 + 4 * i], prof->buttons[i], 4);
    }

    uint8_t *name_raw = &out[160];
    if (!prof->has_custom_name || prof->name_utf16[0] == 0) {
        memset(name_raw, 0xFF, G502_NAME_MAX_CHARS * 2);
    } else {
        memset(name_raw, 0x00, G502_NAME_MAX_CHARS * 2);
        for (int i = 0; i < G502_NAME_MAX_CHARS; i++) {
            uint16_t ch = prof->name_utf16[i];
            if (ch == 0) break;
            name_raw[2 * i]     = (uint8_t)(ch & 0xFFu);
            name_raw[2 * i + 1] = (uint8_t)(ch >> 8);
        }
    }

    g502_sector_seal_crc(out, sector_size);
    return true;
}

int g502_profile_dpi_count(const G502Profile *prof)
{
    if (!prof) return 0;
    int count = 0;
    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        if (prof->dpi[i] != 0 && prof->dpi[i] != 0xFFFFu) {
            count++;
        }
    }
    return count;
}

bool g502_profile_looks_valid(const G502Profile *prof)
{
    if (!prof || prof->raw_len < 255) return false;
    if (!g502_sector_crc_valid(prof->raw, prof->raw_len)) return false;
    if (prof->report_interval_ms != 1 && prof->report_interval_ms != 2 &&
        prof->report_interval_ms != 4 && prof->report_interval_ms != 8) {
        return false;
    }
    if (prof->default_dpi_index >= G502_MAX_DPI_STAGES ||
        prof->shift_dpi_index >= G502_MAX_DPI_STAGES) {
        return false;
    }
    int active = 0;
    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        uint16_t d = prof->dpi[i];
        if (d == 0) continue;
        if (d < G502_DPI_MIN || d > G502_DPI_MAX) return false;
        active++;
    }
    return active > 0;
}

void g502_profile_normalize_dpi(G502Profile *prof, int *active_dpi_index_inout)
{
    if (!prof) return;

    uint16_t packed[G502_MAX_DPI_STAGES] = {0};
    int old_to_new[G502_MAX_DPI_STAGES];
    int n = 0;

    for (int i = 0; i < G502_MAX_DPI_STAGES; i++) {
        old_to_new[i] = -1;
        uint16_t d = prof->dpi[i];
        if (d != 0 && d != 0xFFFFu) {
            packed[n] = g502_clamp_dpi((int)d, G502_DPI_MIN, G502_DPI_MAX, G502_DPI_STEP);
            old_to_new[i] = n;
            n++;
        }
    }

    if (n == 0) {
        packed[0] = 800;
        old_to_new[0] = 0;
        n = 1;
    }

    memcpy(prof->dpi, packed, sizeof(packed));

    if (prof->default_dpi_index < G502_MAX_DPI_STAGES && old_to_new[prof->default_dpi_index] >= 0) {
        prof->default_dpi_index = (uint8_t)old_to_new[prof->default_dpi_index];
    } else {
        prof->default_dpi_index = 0;
    }

    if (prof->shift_dpi_index < G502_MAX_DPI_STAGES && old_to_new[prof->shift_dpi_index] >= 0) {
        prof->shift_dpi_index = (uint8_t)old_to_new[prof->shift_dpi_index];
    } else {
        prof->shift_dpi_index = 0;
    }

    if (active_dpi_index_inout) {
        int cur = *active_dpi_index_inout;
        if (cur >= 0 && cur < G502_MAX_DPI_STAGES && old_to_new[cur] >= 0) {
            *active_dpi_index_inout = old_to_new[cur];
        } else {
            *active_dpi_index_inout = (int)prof->default_dpi_index;
        }
    }

    if (prof->report_interval_ms != 1 && prof->report_interval_ms != 2 &&
        prof->report_interval_ms != 4 && prof->report_interval_ms != 8) {
        prof->report_interval_ms = 1;
    }
}

G502ButtonAction g502_binding_to_action(const uint8_t raw[4])
{
    if (!raw) return G502_ACT_CUSTOM;

    if (raw[0] == 0x80u && raw[1] == 0x00u) {
        return G502_ACT_DISABLED;
    }
    if (raw[0] == 0xFFu && raw[1] == 0xFFu && raw[2] == 0xFFu && raw[3] == 0xFFu) {
        return G502_ACT_DISABLED;
    }
    if (raw[0] == 0x90u) {
        switch (raw[1]) {
            case G502_SPECIAL_PROFILE_CYCLE: return G502_ACT_PROFILE_CYCLE;
            case G502_SPECIAL_PROFILE_NEXT:  return G502_ACT_PROFILE_NEXT;
            case G502_SPECIAL_PROFILE_PREV:  return G502_ACT_PROFILE_PREV;
            case G502_SPECIAL_DPI_UP:        return G502_ACT_DPI_UP;
            case G502_SPECIAL_DPI_DOWN:      return G502_ACT_DPI_DOWN;
            case G502_SPECIAL_DPI_CYCLE:     return G502_ACT_DPI_CYCLE;
            case G502_SPECIAL_DPI_SHIFT:     return G502_ACT_DPI_SHIFT;
            case G502_SPECIAL_DPI_DEFAULT:   return G502_ACT_DPI_DEFAULT;
            case G502_SPECIAL_PROFILE_SELECT:
                if (raw[3] >= 1 && raw[3] <= 5) {
                    return (G502ButtonAction)(G502_ACT_PROFILE_1 + (raw[3] - 1));
                }
                return G502_ACT_CUSTOM;
            default:
                return G502_ACT_CUSTOM;
        }
    }
    return G502_ACT_CUSTOM;
}

void g502_action_to_binding(G502ButtonAction action, const uint8_t existing[4], uint8_t out[4])
{
    if (!out) return;

    if (action == G502_ACT_CUSTOM) {
        if (existing) {
            memcpy(out, existing, 4);
        }
        return;
    }

    if (action == G502_ACT_DISABLED) {
        /* 80 00 FF FF is HID "no action" (avoids libratbag #1898 macro-pointer bug). */
        out[0] = 0x80u;
        out[1] = 0x00u;
        out[2] = 0xFFu;
        out[3] = 0xFFu;
        return;
    }

    /* Preserve firmware rsv/data tail style when modifying an existing 0x90 special binding
     * (except for PROFILE_SELECT which uses rsv=0x00, data=1..5). */
    uint8_t tail_rsv = 0xFFu;
    uint8_t tail_arg = 0xFFu;
    if (existing && existing[0] == 0x90u && existing[1] != G502_SPECIAL_PROFILE_SELECT) {
        tail_rsv = existing[2];
        tail_arg = existing[3];
    }

    out[0] = 0x90u;
    out[2] = tail_rsv;
    out[3] = tail_arg;

    switch (action) {
        case G502_ACT_PROFILE_CYCLE: out[1] = G502_SPECIAL_PROFILE_CYCLE; break;
        case G502_ACT_PROFILE_NEXT:  out[1] = G502_SPECIAL_PROFILE_NEXT;  break;
        case G502_ACT_PROFILE_PREV:  out[1] = G502_SPECIAL_PROFILE_PREV;  break;
        case G502_ACT_DPI_UP:        out[1] = G502_SPECIAL_DPI_UP;        break;
        case G502_ACT_DPI_DOWN:      out[1] = G502_SPECIAL_DPI_DOWN;      break;
        case G502_ACT_DPI_CYCLE:     out[1] = G502_SPECIAL_DPI_CYCLE;     break;
        case G502_ACT_DPI_SHIFT:     out[1] = G502_SPECIAL_DPI_SHIFT;     break;
        case G502_ACT_DPI_DEFAULT:   out[1] = G502_SPECIAL_DPI_DEFAULT;   break;
        case G502_ACT_PROFILE_1:
        case G502_ACT_PROFILE_2:
        case G502_ACT_PROFILE_3:
        case G502_ACT_PROFILE_4:
        case G502_ACT_PROFILE_5:
            out[1] = G502_SPECIAL_PROFILE_SELECT;
            out[2] = 0x00u;
            out[3] = (uint8_t)(1 + (action - G502_ACT_PROFILE_1));
            break;
        default:
            if (existing) memcpy(out, existing, 4);
            break;
    }
}

void g502_binding_describe(const uint8_t raw[4], char *buf, size_t buf_size)
{
    if (!buf || buf_size == 0) return;
    if (!raw) {
        snprintf(buf, buf_size, "Unknown");
        return;
    }

    if (raw[0] == 0xFFu && raw[1] == 0xFFu && raw[2] == 0xFFu && raw[3] == 0xFFu) {
        snprintf(buf, buf_size, "Unassigned");
        return;
    }
    if (raw[0] == 0x80u) {
        switch (raw[1]) {
            case 0x00u: snprintf(buf, buf_size, "Disabled"); return;
            case 0x01u: {
                uint16_t m = (uint16_t)(((uint16_t)raw[2] << 8) | raw[3]);
                snprintf(buf, buf_size, "Mouse Btn 0x%04X", m);
                return;
            }
            case 0x02u:
                snprintf(buf, buf_size, "Key mod=0x%02X hid=0x%02X", raw[2], raw[3]);
                return;
            case 0x03u:
                snprintf(buf, buf_size, "Media 0x%04X", (unsigned)(((uint16_t)raw[2] << 8) | raw[3]));
                return;
            default:
                break;
        }
    } else if (raw[0] == 0x90u) {
        switch (raw[1]) {
            case G502_SPECIAL_TILT_LEFT:     snprintf(buf, buf_size, "Tilt Left"); return;
            case G502_SPECIAL_TILT_RIGHT:    snprintf(buf, buf_size, "Tilt Right"); return;
            case G502_SPECIAL_DPI_UP:        snprintf(buf, buf_size, "DPI Up"); return;
            case G502_SPECIAL_DPI_DOWN:      snprintf(buf, buf_size, "DPI Down"); return;
            case G502_SPECIAL_DPI_CYCLE:     snprintf(buf, buf_size, "Cycle DPI"); return;
            case G502_SPECIAL_DPI_DEFAULT:   snprintf(buf, buf_size, "Default DPI"); return;
            case G502_SPECIAL_DPI_SHIFT:     snprintf(buf, buf_size, "DPI Shift"); return;
            case G502_SPECIAL_PROFILE_NEXT:  snprintf(buf, buf_size, "Next Profile"); return;
            case G502_SPECIAL_PROFILE_PREV:  snprintf(buf, buf_size, "Previous Profile"); return;
            case G502_SPECIAL_PROFILE_CYCLE: snprintf(buf, buf_size, "Cycle Profile"); return;
            case G502_SPECIAL_GSHIFT:        snprintf(buf, buf_size, "G-Shift"); return;
            case G502_SPECIAL_PROFILE_SELECT:
                snprintf(buf, buf_size, "Profile %u", (unsigned)raw[3]);
                return;
            default:
                snprintf(buf, buf_size, "Special 0x%02X", raw[1]);
                return;
        }
    } else if (raw[0] < 0x80u) {
        snprintf(buf, buf_size, "Macro (sec %u)", (unsigned)raw[1]);
        return;
    }

    snprintf(buf, buf_size, "Raw %02X %02X %02X %02X", raw[0], raw[1], raw[2], raw[3]);
}

void g502_profile_get_name_utf8(const G502Profile *prof, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!prof || !prof->has_custom_name) return;

    size_t pos = 0;
    for (int i = 0; i < G502_NAME_MAX_CHARS && prof->name_utf16[i] != 0; i++) {
        uint32_t cp = prof->name_utf16[i];
        /* Handle UTF-16 surrogate pair if present. */
        if (cp >= 0xD800u && cp <= 0xDBFFu && (i + 1) < G502_NAME_MAX_CHARS) {
            uint32_t lo = prof->name_utf16[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                i++;
            }
        }
        if (cp < 0x80u) {
            if (pos + 1 >= out_size) break;
            out[pos++] = (char)cp;
        } else if (cp < 0x800u) {
            if (pos + 2 >= out_size) break;
            out[pos++] = (char)(0xC0u | (cp >> 6));
            out[pos++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            if (pos + 3 >= out_size) break;
            out[pos++] = (char)(0xE0u | (cp >> 12));
            out[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            out[pos++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            if (pos + 4 >= out_size) break;
            out[pos++] = (char)(0xF0u | (cp >> 18));
            out[pos++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            out[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            out[pos++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    out[pos] = '\0';
}

void g502_profile_set_name_utf8(G502Profile *prof, const char *utf8)
{
    if (!prof) return;
    memset(prof->name_utf16, 0, sizeof(prof->name_utf16));
    if (!utf8 || utf8[0] == '\0') {
        prof->has_custom_name = false;
        return;
    }

    int out_idx = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p != 0 && out_idx < G502_NAME_MAX_CHARS) {
        uint32_t cp = 0;
        if ((*p & 0x80u) == 0) {
            cp = *p++;
        } else if ((*p & 0xE0u) == 0xC0u && p[1] != 0) {
            cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] != 0 && p[2] != 0) {
            cp = ((uint32_t)(p[0] & 0x0Fu) << 12) |
                 ((uint32_t)(p[1] & 0x3Fu) << 6)  |
                 (uint32_t)(p[2] & 0x3Fu);
            p += 3;
        } else if ((*p & 0xF8u) == 0xF0u && p[1] != 0 && p[2] != 0 && p[3] != 0) {
            cp = ((uint32_t)(p[0] & 0x07u) << 18) |
                 ((uint32_t)(p[1] & 0x3Fu) << 12) |
                 ((uint32_t)(p[2] & 0x3Fu) << 6)  |
                 (uint32_t)(p[3] & 0x3Fu);
            p += 4;
        } else {
            p++;
            continue;
        }

        if (cp <= 0xFFFFu) {
            prof->name_utf16[out_idx++] = (uint16_t)cp;
        } else if (cp <= 0x10FFFFu && out_idx + 1 < G502_NAME_MAX_CHARS) {
            cp -= 0x10000u;
            prof->name_utf16[out_idx++] = (uint16_t)(0xD800u + (cp >> 10));
            prof->name_utf16[out_idx++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
        }
    }
    prof->name_utf16[out_idx] = 0;
    prof->has_custom_name = (out_idx > 0);
}
