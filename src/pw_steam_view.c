/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "pw_steam_view.h"

#include <string.h>

/* text[0, length) at out[*used], with the terminator; 0 when it does not
 * fit in size with it. No stdio: this is core code. */
static int put(char *out, size_t size, size_t *used, const char *text, size_t length)
{
    if (*used >= size || length >= size - *used) return 0;
    memcpy(out + *used, text, length);
    *used += length;
    out[*used] = 0;
    return 1;
}

int pw_steam_install_dir_valid(const char *name, size_t length)
{
    if (!name || !length || length >= PW_STEAM_INSTALL_DIR_CAPACITY) return 0;
    if ((length == 1 && name[0] == '.') || (length == 2 && name[0] == '.' && name[1] == '.')) return 0;
    if (name[length - 1] == ' ' || name[length - 1] == '.') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || strchr("\\/:*?\"<>|", c)) return 0;
    }
    return 1;
}

int pw_steam_view_root(const char *install_dir, char *out, size_t size)
{
    size_t used = 0;

    if (!install_dir || !out || !size || !pw_steam_install_dir_valid(install_dir, strlen(install_dir))) return -1;
    if (!put(out, size, &used, PW_STEAM_COMMON_WINDOWS, strlen(PW_STEAM_COMMON_WINDOWS)) ||
        !put(out, size, &used, "\\", 1) || !put(out, size, &used, install_dir, strlen(install_dir))) {
        out[0] = 0;
        return -1;
    }
    return 0;
}

static int ascii_lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

int pw_steam_view_map(const char *from_root, const char *to_root, const char *path, char *out, size_t size)
{
    size_t from = from_root ? strlen(from_root) : 0, i, used = 0;

    if (!from_root || !to_root || !path || !out || !size) return -1;
    for (i = 0; i < from && path[i] && ascii_lower((unsigned char)path[i]) == ascii_lower((unsigned char)from_root[i]); i++) {}
    if (!from || i < from || (path[from] && path[from] != '\\')) {
        if (!put(out, size, &used, path, strlen(path))) { out[0] = 0; return -1; }
        return 0;
    }
    if (!put(out, size, &used, to_root, strlen(to_root)) ||
        !put(out, size, &used, path + from, strlen(path + from))) { out[0] = 0; return -1; }
    return 1;
}

long pw_steam_view_table(const char *existing, size_t existing_length, const char *install_dir,
                         const char *target, char *out, size_t size)
{
    size_t used = 0, name_length;
    int found = 0;
    const char *line = existing, *end = existing ? existing + existing_length : NULL;
    const size_t target_length = target ? strlen(target) : 0;

    if (!install_dir || !target || !target[0] || !out || !size || strchr(target, '\n') || strchr(target, '\t') ||
        !pw_steam_install_dir_valid(install_dir, strlen(install_dir)) || (existing_length && !existing))
        return -1;
    name_length = strlen(install_dir);
    while (line && line < end) {
        const char *newline = memchr(line, '\n', (size_t)(end - line)), *next;
        const char *tab;
        size_t length;

        next = newline ? newline + 1 : end;
        length = (size_t)((newline ? newline : end) - line);
        if (length) {
            tab = memchr(line, '\t', length);
            if (!tab || tab == line || tab + 1 == line + length) return -1;
            size_t name = (size_t)(tab - line);
            if (name == name_length && !memcmp(line, install_dir, name_length)) found = 1;
            if (!put(out, size, &used, line, name) || !put(out, size, &used, "\t", 1) ||
                !put(out, size, &used, target, target_length) || !put(out, size, &used, "\n", 1))
                return -1;
        }
        line = next;
    }
    if (found) return (long)used;
    if (!put(out, size, &used, install_dir, name_length) || !put(out, size, &used, "\t", 1) ||
        !put(out, size, &used, target, target_length) || !put(out, size, &used, "\n", 1))
        return -1;
    return (long)used;
}
