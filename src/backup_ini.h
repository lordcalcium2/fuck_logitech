#ifndef G502_BACKUP_INI_H
#define G502_BACKUP_INI_H

#include "onboard.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool minimize_to_tray;
} G502AppPrefs;

/* Serialize app prefs + onboard directory + profiles to a human-readable plain-text INI string.
 * Returns number of bytes written (excluding NUL), or 0 on error.
 */
size_t g502_ini_format(const G502AppPrefs *prefs,
                       const G502Directory *dir,
                       const G502Profile profiles[G502_MAX_PROFILES],
                       size_t profile_count,
                       char *out, size_t out_size);

/* Parse app prefs from INI text (leaves defaults intact if keys missing). */
void g502_ini_parse_prefs(const char *ini_text, G502AppPrefs *prefs_inout);

/* Apply profile settings from INI text onto an existing directory + profile array
 * (preserving untouched raw bytes like G-Shift and LEDs in each profile!).
 * Returns true if at least one profile section was parsed.
 */
bool g502_ini_apply_profiles(const char *ini_text,
                             G502Directory *dir_inout,
                             G502Profile profiles_inout[G502_MAX_PROFILES],
                             size_t profile_count);

#ifdef __cplusplus
}
#endif

#endif /* G502_BACKUP_INI_H */
