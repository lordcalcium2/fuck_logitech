#include "backup_ini.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void appendf(char *out, size_t out_size, size_t *pos, const char *fmt, ...)
{
    if (!out || !pos || *pos >= out_size) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *pos, out_size - *pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t add = (size_t)n;
        if (*pos + add >= out_size) {
            *pos = out_size - 1;
        } else {
            *pos += add;
        }
    }
}

size_t g502_ini_format(const G502AppPrefs *prefs,
                       const G502Directory *dir,
                       const G502Profile profiles[G502_MAX_PROFILES],
                       size_t profile_count,
                       char *out, size_t out_size)
{
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    size_t pos = 0;

    appendf(out, out_size, &pos,
            "; G502 HERO DPI - Plain-Text Backup (auto-saved alongside mouse onboard flash)\r\n");

    if (prefs) {
        appendf(out, out_size, &pos,
                "[app]\r\n"
                "minimize_to_tray=%d\r\n\r\n",
                prefs->minimize_to_tray ? 1 : 0);
    }

    if (dir && profiles && profile_count > 0) {
        if (profile_count > G502_MAX_PROFILES) profile_count = G502_MAX_PROFILES;
        for (size_t i = 0; i < profile_count; i++) {
            const G502Profile *p = &profiles[i];
            char name[128];
            g502_profile_get_name_utf8(p, name, sizeof(name));

            /* Sanitize newlines in name just in case. */
            for (char *c = name; *c; c++) {
                if (*c == '\r' || *c == '\n') *c = ' ';
            }

            appendf(out, out_size, &pos, "[profile%u]\r\n", (unsigned)(i + 1));
            appendf(out, out_size, &pos, "enabled=%d\r\n",
                    (i < dir->count && dir->entries[i].enabled) ? 1 : 0);
            appendf(out, out_size, &pos, "name=%s\r\n", name);
            appendf(out, out_size, &pos, "polling_ms=%u\r\n", (unsigned)p->report_interval_ms);
            appendf(out, out_size, &pos, "default_dpi=%u\r\n", (unsigned)p->default_dpi_index);
            appendf(out, out_size, &pos, "shift_dpi=%u\r\n", (unsigned)p->shift_dpi_index);

            appendf(out, out_size, &pos, "dpi=");
            bool first = true;
            for (int d = 0; d < G502_MAX_DPI_STAGES; d++) {
                if (p->dpi[d] == 0 || p->dpi[d] == 0xFFFFu) continue;
                appendf(out, out_size, &pos, "%s%u", first ? "" : ",", (unsigned)p->dpi[d]);
                first = false;
            }
            appendf(out, out_size, &pos, "\r\n");

            const int slots[4] = {
                G502_BTN_SNIPER_G6,
                G502_BTN_DPI_DN_G7,
                G502_BTN_DPI_UP_G8,
                G502_BTN_PROFILE_G9
            };
            const char *keys[4] = { "btn_g6", "btn_g7", "btn_g8", "btn_g9" };
            for (int b = 0; b < 4; b++) {
                const uint8_t *raw = p->buttons[slots[b]];
                appendf(out, out_size, &pos, "%s=%02X%02X%02X%02X\r\n",
                        keys[b], raw[0], raw[1], raw[2], raw[3]);
            }
            appendf(out, out_size, &pos, "\r\n");
        }
    }

    return pos;
}

static char *trim_whitespace(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static bool parse_hex4(const char *s, uint8_t out[4])
{
    uint8_t tmp[4];
    int got = 0;
    while (*s && got < 4) {
        while (*s && (isspace((unsigned char)*s) || *s == ':')) s++;
        if (!isxdigit((unsigned char)s[0]) || !isxdigit((unsigned char)s[1])) {
            return false;
        }
        char pair[3] = { s[0], s[1], '\0' };
        tmp[got++] = (uint8_t)strtoul(pair, NULL, 16);
        s += 2;
    }
    if (got != 4) return false;
    memcpy(out, tmp, 4);
    return true;
}

static void parse_dpi_csv(const char *val, uint16_t out[G502_MAX_DPI_STAGES])
{
    memset(out, 0, sizeof(uint16_t) * G502_MAX_DPI_STAGES);
    int idx = 0;
    const char *p = val;
    while (*p && idx < G502_MAX_DPI_STAGES) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p) {
            while (*p && *p != ',') p++;
            continue;
        }
        if (v > 0) {
            out[idx++] = g502_clamp_dpi((int)v, G502_DPI_MIN, G502_DPI_MAX, G502_DPI_STEP);
        }
        p = end;
    }
}

void g502_ini_parse_prefs(const char *ini_text, G502AppPrefs *prefs_inout)
{
    if (!ini_text || !prefs_inout) return;

    bool in_app = false;
    const char *p = ini_text;
    char line[256];

    while (*p) {
        size_t len = 0;
        while (*p && *p != '\n' && *p != '\r') {
            if (len + 1 < sizeof(line)) line[len++] = *p;
            p++;
        }
        while (*p == '\r' || *p == '\n') p++;
        line[len] = '\0';

        char *s = trim_whitespace(line);
        if (s[0] == '\0' || s[0] == ';' || s[0] == '#') continue;

        if (s[0] == '[') {
            in_app = (strcmp(s, "[app]") == 0);
            continue;
        }
        if (!in_app) continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);

        if (strcmp(key, "minimize_to_tray") == 0) {
            prefs_inout->minimize_to_tray = (atoi(val) != 0);
        }
    }
}

bool g502_ini_apply_profiles(const char *ini_text,
                             G502Directory *dir_inout,
                             G502Profile profiles_inout[G502_MAX_PROFILES],
                             size_t profile_count)
{
    if (!ini_text || !dir_inout || !profiles_inout || profile_count == 0) return false;
    if (profile_count > G502_MAX_PROFILES) profile_count = G502_MAX_PROFILES;

    int cur_prof = -1;
    bool parsed_any = false;
    const char *p = ini_text;
    char line[256];

    while (*p) {
        size_t len = 0;
        while (*p && *p != '\n' && *p != '\r') {
            if (len + 1 < sizeof(line)) line[len++] = *p;
            p++;
        }
        while (*p == '\r' || *p == '\n') p++;
        line[len] = '\0';

        char *s = trim_whitespace(line);
        if (s[0] == '\0' || s[0] == ';' || s[0] == '#') continue;

        if (s[0] == '[') {
            cur_prof = -1;
            unsigned num = 0;
            if (sscanf(s, "[profile%u]", &num) == 1 && num >= 1 && num <= profile_count) {
                cur_prof = (int)(num - 1);
                parsed_any = true;
            }
            continue;
        }

        if (cur_prof < 0) continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);

        G502Profile *prof = &profiles_inout[cur_prof];
        if (strcmp(key, "enabled") == 0) {
            if ((size_t)cur_prof < dir_inout->count) {
                dir_inout->entries[cur_prof].enabled = (atoi(val) != 0);
            }
        } else if (strcmp(key, "name") == 0) {
            g502_profile_set_name_utf8(prof, val);
        } else if (strcmp(key, "polling_ms") == 0) {
            int ms = atoi(val);
            if (ms == 1 || ms == 2 || ms == 4 || ms == 8) {
                prof->report_interval_ms = (uint8_t)ms;
            }
        } else if (strcmp(key, "default_dpi") == 0) {
            int idx = atoi(val);
            if (idx >= 0 && idx < G502_MAX_DPI_STAGES) {
                prof->default_dpi_index = (uint8_t)idx;
            }
        } else if (strcmp(key, "shift_dpi") == 0) {
            int idx = atoi(val);
            if (idx >= 0 && idx < G502_MAX_DPI_STAGES) {
                prof->shift_dpi_index = (uint8_t)idx;
            }
        } else if (strcmp(key, "dpi") == 0) {
            parse_dpi_csv(val, prof->dpi);
        } else if (strcmp(key, "btn_g6") == 0) {
            parse_hex4(val, prof->buttons[G502_BTN_SNIPER_G6]);
        } else if (strcmp(key, "btn_g7") == 0) {
            parse_hex4(val, prof->buttons[G502_BTN_DPI_DN_G7]);
        } else if (strcmp(key, "btn_g8") == 0) {
            parse_hex4(val, prof->buttons[G502_BTN_DPI_UP_G8]);
        } else if (strcmp(key, "btn_g9") == 0) {
            parse_hex4(val, prof->buttons[G502_BTN_PROFILE_G9]);
        }
    }

    if (parsed_any) {
        /* Guarantee at least one enabled profile and normalized DPI arrays. */
        bool any_enabled = false;
        for (size_t i = 0; i < profile_count && i < dir_inout->count; i++) {
            if (dir_inout->entries[i].enabled) any_enabled = true;
            g502_profile_normalize_dpi(&profiles_inout[i], NULL);
        }
        if (!any_enabled && dir_inout->count > 0) {
            dir_inout->entries[0].enabled = true;
        }
    }

    return parsed_any;
}
