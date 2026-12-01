/* SPDX-License-Identifier: LGPL-2.1-or-later */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pread, arc4random_buf and memfd on the host */
#endif
#include "pw_xvc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wmmintrin.h>
#include <emmintrin.h>

/* ---- AES-128 with AES-NI (the PS5's Zen 2 and every host we test on have it) ---- */

#define PW_XVC_AES __attribute__((target("aes,sse2")))

PW_XVC_AES static __m128i expand_step(__m128i key, __m128i assist)
{
    assist = _mm_shuffle_epi32(assist, 0xff);
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    return _mm_xor_si128(key, assist);
}

PW_XVC_AES static void expand_key(const uint8_t key[16], __m128i schedule[11])
{
    schedule[0] = _mm_loadu_si128((const __m128i *)key);
#define STEP(i, rcon) schedule[i] = expand_step(schedule[i - 1], _mm_aeskeygenassist_si128(schedule[i - 1], rcon))
    STEP(1, 0x01); STEP(2, 0x02); STEP(3, 0x04); STEP(4, 0x08); STEP(5, 0x10);
    STEP(6, 0x20); STEP(7, 0x40); STEP(8, 0x80); STEP(9, 0x1b); STEP(10, 0x36);
#undef STEP
}

PW_XVC_AES static void store_schedule(uint8_t *out, const __m128i schedule[11])
{
    for (int i = 0; i < 11; i++) _mm_storeu_si128((__m128i *)(out + 16 * i), schedule[i]);
}

PW_XVC_AES static void load_schedule(const uint8_t *in, __m128i schedule[11])
{
    for (int i = 0; i < 11; i++) schedule[i] = _mm_loadu_si128((const __m128i *)(in + 16 * i));
}

PW_XVC_AES static __m128i encrypt_block(__m128i block, const __m128i k[11])
{
    block = _mm_xor_si128(block, k[0]);
    for (int i = 1; i < 10; i++) block = _mm_aesenc_si128(block, k[i]);
    return _mm_aesenclast_si128(block, k[10]);
}

PW_XVC_AES static __m128i decrypt_block(__m128i block, const __m128i k[11])
{
    block = _mm_xor_si128(block, k[0]);
    for (int i = 1; i < 10; i++) block = _mm_aesdec_si128(block, k[i]);
    return _mm_aesdeclast_si128(block, k[10]);
}

PW_XVC_AES void pw_xvc_keys_init(PwXvcKeys *keys, const uint8_t key[PW_XVC_KEY])
{
    __m128i enc[11], dec[11];

    expand_key(key, enc);
    store_schedule(keys->tweak, enc);
    expand_key(key + 16, enc);
    dec[0] = enc[10];
    for (int i = 1; i < 10; i++) dec[i] = _mm_aesimc_si128(enc[10 - i]);
    dec[10] = enc[0];
    store_schedule(keys->data, dec);
    memset(enc, 0, sizeof(enc));
    memset(dec, 0, sizeof(dec));
}

void pw_xvc_keys_clear(PwXvcKeys *keys)
{
    volatile uint8_t *p = (volatile uint8_t *)keys;
    for (size_t i = 0; i < sizeof(*keys); i++) p[i] = 0;
}

/* T * x in GF(2^128), T little-endian, reduction polynomial x^128+x^7+x^2+x+1. */
PW_XVC_AES static __m128i gf_mul_x(__m128i t)
{
    uint8_t b[16], carry = 0;

    _mm_storeu_si128((__m128i *)b, t);
    for (int i = 0; i < 16; i++) {
        uint8_t next = b[i] >> 7;
        b[i] = (uint8_t)(b[i] << 1) | carry;
        carry = next;
    }
    if (carry) b[0] ^= 0x87;
    return _mm_loadu_si128((const __m128i *)b);
}

static void tweak_bytes(uint8_t out[16], uint32_t unit, uint32_t region_id, const uint8_t vduid[8])
{
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(unit >> (8 * i));
        out[4 + i] = (uint8_t)(region_id >> (8 * i));
    }
    memcpy(out + 8, vduid, 8);
}

PW_XVC_AES void pw_xvc_decrypt_page(uint8_t page[PW_XVC_PAGE], const PwXvcKeys *keys,
                                    uint32_t region_id, const uint8_t vduid[8], uint32_t unit)
{
    __m128i tk[11], dk[11], t;
    uint8_t tweak[16];

    load_schedule(keys->tweak, tk);
    load_schedule(keys->data, dk);
    tweak_bytes(tweak, unit, region_id, vduid);
    t = encrypt_block(_mm_loadu_si128((const __m128i *)tweak), tk);
    for (size_t off = 0; off < PW_XVC_PAGE; off += 16) {
        __m128i block = _mm_loadu_si128((const __m128i *)(page + off));
        block = _mm_xor_si128(decrypt_block(_mm_xor_si128(block, t), dk), t);
        _mm_storeu_si128((__m128i *)(page + off), block);
        t = gf_mul_x(t);
    }
}

PW_XVC_AES void pw_xvc_encrypt_page(uint8_t page[PW_XVC_PAGE], const uint8_t key[PW_XVC_KEY],
                                    uint32_t region_id, const uint8_t vduid[8], uint32_t unit)
{
    __m128i tk[11], ek[11], t;
    uint8_t tweak[16];

    expand_key(key, tk);
    expand_key(key + 16, ek);
    tweak_bytes(tweak, unit, region_id, vduid);
    t = encrypt_block(_mm_loadu_si128((const __m128i *)tweak), tk);
    for (size_t off = 0; off < PW_XVC_PAGE; off += 16) {
        __m128i block = _mm_loadu_si128((const __m128i *)(page + off));
        block = _mm_xor_si128(encrypt_block(_mm_xor_si128(block, t), ek), t);
        _mm_storeu_si128((__m128i *)(page + off), block);
        t = gf_mul_x(t);
    }
}

/* ---- manifest ---- */

static int safe_path(const char *path)
{
    const char *p = path;

    if (!*path || *path == '/') return 0;
    while (*p) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (!len || (len == 1 && p[0] == '.') || (len == 2 && p[0] == '.' && p[1] == '.')) return 0;
        for (size_t i = 0; i < len; i++)
            if (p[i] == '\\' || p[i] == ':' || (unsigned char)p[i] < 0x20) return 0;
        if (!end) break;
        p = end + 1;
    }
    return 1;
}

static int copy_field(char *out, size_t size, const char *start, size_t len)
{
    if (len >= size) return -1;
    memcpy(out, start, len);
    out[len] = 0;
    return 0;
}

static int parse_u64(const char *text, int base, uint64_t max, uint64_t *out)
{
    char *end;
    unsigned long long value;

    if (!*text || *text == '-' || *text == '+' || *text == ' ') return -1;
    errno = 0;
    value = strtoull(text, &end, base);
    if (errno || *end || value > max) return -1;
    *out = value;
    return 0;
}

static int hex_byte(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

enum { FIELDS_MAX = 8, FIELD_MAX = PW_XVC_PATH_MAX };

static int split(const char *line, size_t len, char fields[FIELDS_MAX][FIELD_MAX])
{
    int count = 0;
    size_t start = 0;

    for (size_t i = 0; i <= len; i++) {
        if (i == len || line[i] == '\t') {
            if (count == FIELDS_MAX || copy_field(fields[count], FIELD_MAX, line + start, i - start))
                return -1;
            count++;
            start = i + 1;
        }
    }
    return count;
}

int pw_xvc_manifest_parse(const char *text, size_t size, PwXvcManifest *out)
{
    static char fields[FIELDS_MAX][FIELD_MAX];
    size_t pos = 0;
    int line_no = 0, have_id = 0, have_entry = 0;

    if (!text || !out) return -1;
    memset(out, 0, sizeof(*out));
    while (pos < size) {
        const char *line = text + pos;
        const char *nl = memchr(line, '\n', size - pos);
        size_t len = nl ? (size_t)(nl - line) : size - pos;
        int count;

        pos += len + (nl ? 1 : 0);
        if (len && line[len - 1] == '\r') len--;
        if (!len) continue;
        if (memchr(line, 0, len)) return -1;
        if ((count = split(line, len, fields)) < 0) return -1;
        if (line_no++ == 0) {
            if (count != 2 || strcmp(fields[0], "playden-xbox-manifest") || strcmp(fields[1], "1"))
                return -1;
        } else if (!strcmp(fields[0], "content-id")) {
            if (count != 2 || have_id || strlen(fields[1]) != 36) return -1;
            strcpy(out->content_id, fields[1]);
            have_id = 1;
        } else if (!strcmp(fields[0], "entry")) {
            if (count != 2 || have_entry || !safe_path(fields[1])) return -1;
            strcpy(out->entry, fields[1]);
            have_entry = 1;
        } else if (!strcmp(fields[0], "image")) {
            PwXvcImage *image;
            uint64_t value;

            if (count != 7 || out->count == PW_XVC_MAX_IMAGES || !safe_path(fields[1])) return -1;
            image = &out->images[out->count];
            strcpy(image->path, fields[1]);
            if (parse_u64(fields[2], 10, UINT64_MAX / 2, &image->length) || !image->length) return -1;
            if (parse_u64(fields[3], 16, UINT32_MAX, &value)) return -1;
            image->region_id = (uint32_t)value;
            if (strlen(fields[4]) != 16) return -1;
            for (int i = 0; i < 8; i++) {
                int hi = hex_byte(fields[4][2 * i]), lo = hex_byte(fields[4][2 * i + 1]);
                if (hi < 0 || lo < 0) return -1;
                image->vduid[i] = (uint8_t)(hi << 4 | lo);
            }
            if (parse_u64(fields[5], 10, UINT64_MAX / 8, &image->first_unit)) return -1;
            if (parse_u64(fields[6], 10, UINT32_MAX, &value)) return -1;
            image->unit_count = (uint32_t)value;
            if (image->unit_count != (image->length + PW_XVC_PAGE - 1) / PW_XVC_PAGE) return -1;
            for (size_t i = 0; i < out->count; i++)
                if (!strcmp(out->images[i].path, image->path)) return -1;
            out->count++;
        } else {
            return -1;   /* unknown records: a newer exporter, refuse rather than guess */
        }
    }
    if (!have_id || !have_entry || !out->count || !pw_xvc_manifest_find(out, out->entry)) return -1;
    return 0;
}

const PwXvcImage *pw_xvc_manifest_find(const PwXvcManifest *manifest, const char *path)
{
    for (size_t i = 0; i < manifest->count; i++)
        if (!strcmp(manifest->images[i].path, path)) return &manifest->images[i];
    return NULL;
}

static int read_all(int fd, void *buffer, size_t size, uint64_t offset)
{
    uint8_t *p = buffer;

    while (size) {
        ssize_t got = pread(fd, p, size, (off_t)offset);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) {
            if (!got) errno = EIO;
            return -1;
        }
        p += got; size -= (size_t)got; offset += (uint64_t)got;
    }
    return 0;
}

static int write_all(int fd, const void *buffer, size_t size, uint64_t offset)
{
    const uint8_t *p = buffer;

    while (size) {
        ssize_t put = pwrite(fd, p, size, (off_t)offset);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) {
            if (!put) errno = EIO;
            return -1;
        }
        p += put; size -= (size_t)put; offset += (uint64_t)put;
    }
    return 0;
}

int pw_xvc_manifest_load(const char *host_root, PwXvcManifest *out)
{
    char path[PW_XVC_PATH_MAX + 64];
    struct stat st;
    char *text;
    int fd, status = -1;

    if (snprintf(path, sizeof(path), "%s/%s", host_root, PW_XVC_MANIFEST_NAME) >= (int)sizeof(path))
        return -1;
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > (1 << 20)) {
        close(fd);
        return -1;
    }
    if ((text = malloc((size_t)st.st_size))) {
        if (!read_all(fd, text, (size_t)st.st_size, 0))
            status = pw_xvc_manifest_parse(text, (size_t)st.st_size, out);
        free(text);
    }
    close(fd);
    return status;
}

/* ---- images ---- */

static int pe_header_size(const uint8_t *head, size_t size, size_t *headers)
{
    uint32_t pe, at;

    if (size < 0x40 || head[0] != 'M' || head[1] != 'Z') return -1;
    pe = (uint32_t)head[0x3c] | (uint32_t)head[0x3d] << 8 | (uint32_t)head[0x3e] << 16 |
         (uint32_t)head[0x3f] << 24;
    at = pe + 24 + 60;   /* OptionalHeader.SizeOfHeaders */
    if (pe > size - 4 || at > size - 4 || memcmp(head + pe, "PE\0\0", 4)) return -1;
    *headers = (uint32_t)head[at] | (uint32_t)head[at + 1] << 8 | (uint32_t)head[at + 2] << 16 |
               (uint32_t)head[at + 3] << 24;
    return *headers ? 0 : -1;
}

int pw_xvc_decrypt_image(int in_fd, int out_fd, const PwXvcImage *image, const uint32_t *units,
                         const PwXvcKeys *keys)
{
    uint8_t page[PW_XVC_PAGE];
    struct stat st;
    size_t headers;

    if (!image || !units || !keys || !image->unit_count) {
        errno = EINVAL;
        return -1;
    }
    if (fstat(in_fd, &st) || (uint64_t)st.st_size < (uint64_t)image->unit_count * PW_XVC_PAGE) {
        errno = EBADMSG;   /* a ciphertext file always holds whole pages */
        return -1;
    }
    for (uint32_t i = 0; i < image->unit_count; i++) {
        uint64_t offset = (uint64_t)i * PW_XVC_PAGE;
        size_t length = image->length - offset < PW_XVC_PAGE ? (size_t)(image->length - offset) : PW_XVC_PAGE;

        if (read_all(in_fd, page, sizeof(page), offset)) return -1;
        pw_xvc_decrypt_page(page, keys, image->region_id, image->vduid, units[i]);
        if (i == 0 && pe_header_size(page, sizeof(page), &headers)) {
            memset(page, 0, sizeof(page));
            errno = EBADMSG;
            return -1;
        }
        if (write_all(out_fd, page, length, offset)) {
            memset(page, 0, sizeof(page));
            return -1;
        }
    }
    memset(page, 0, sizeof(page));
    return 0;
}

int pw_xvc_write_stub(int image_fd, const char *stub_path)
{
    uint8_t *head;
    struct stat st;
    size_t headers;
    int fd, status = -1;

    if (fstat(image_fd, &st) || st.st_size < 0x40) {
        errno = EBADMSG;
        return -1;
    }
    if (!(head = malloc(PW_XVC_PAGE))) return -1;
    if (read_all(image_fd, head, st.st_size < PW_XVC_PAGE ? (size_t)st.st_size : PW_XVC_PAGE, 0) ||
        pe_header_size(head, st.st_size < PW_XVC_PAGE ? (size_t)st.st_size : PW_XVC_PAGE, &headers) ||
        headers > (size_t)st.st_size || headers > (16u << 20)) {
        free(head);
        errno = EBADMSG;
        return -1;
    }
    if (headers > PW_XVC_PAGE) {
        uint8_t *bigger = realloc(head, headers);
        if (!bigger || read_all(image_fd, bigger, headers, 0)) {
            free(bigger ? bigger : head);
            return -1;
        }
        head = bigger;
    }
    if ((fd = open(stub_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755)) >= 0) {
        if (!write_all(fd, head, headers, 0) && !ftruncate(fd, st.st_size)) status = 0;
        if (close(fd)) status = -1;
        if (status) unlink(stub_path);
    }
    free(head);
    return status;
}

/* ---- launch ---- */

static int fail(char *error, size_t size, const char *what, const char *detail)
{
    if (error && size) snprintf(error, size, "%s%s%s", what, detail ? ": " : "", detail ? detail : "");
    return -1;
}

/* "\??\Z:" + host path with '\' separators, as Wine names a host file. */
static int append_entry(PwXvcLaunch *out, size_t *used, int fd, const char *host_path)
{
    int written = snprintf(out->map + *used, sizeof(out->map) - *used, "%s%d:\\??\\Z:", *used ? "|" : "", fd);
    size_t len;

    if (written < 0 || (size_t)written >= sizeof(out->map) - *used) return -1;
    *used += (size_t)written;
    len = strlen(host_path);
    if (len >= sizeof(out->map) - *used) return -1;
    for (size_t i = 0; i < len; i++) {
        if (host_path[i] == '|') return -1;
        out->map[*used + i] = host_path[i] == '/' ? '\\' : host_path[i];
    }
    *used += len;
    out->map[*used] = 0;
    return 0;
}

void pw_xvc_launch_close(PwXvcLaunch *launch)
{
    if (!launch) return;
    for (size_t i = 0; i < launch->count; i++)
        if (launch->fds[i] >= 0) close(launch->fds[i]);
    launch->count = 0;
    launch->map[0] = 0;
}

int pw_xvc_launch_prepare(const char *host_root, const char *start, const uint8_t key[PW_XVC_KEY],
                          const PwXvcOps *ops, PwXvcLaunch *out, char *error, size_t error_size)
{
    static PwXvcManifest manifest;
    char path[PW_XVC_PATH_MAX * 2];
    uint32_t *units = NULL;
    PwXvcKeys keys;
    size_t used = 0, entry_index = 0;
    int units_fd = -1;

    if (!host_root || host_root[0] != '/' || !key || !ops || !ops->anonymous_fd || !out)
        return fail(error, error_size, "invalid launch request", NULL);
    memset(out, 0, sizeof(*out));
    if (pw_xvc_manifest_load(host_root, &manifest))
        return fail(error, error_size, "the game folder has no valid " PW_XVC_MANIFEST_NAME, NULL);
    if (!start) start = manifest.entry;
    if (!pw_xvc_manifest_find(&manifest, start))
        return fail(error, error_size, "the program is not one of the game's encrypted images", start);
    snprintf(path, sizeof(path), "%s/%s", host_root, PW_XVC_UNITS_NAME);
    if ((units_fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
        return fail(error, error_size, "cannot open " PW_XVC_UNITS_NAME, strerror(errno));

    pw_xvc_keys_init(&keys, key);
    for (size_t i = 0; i < manifest.count; i++) {
        const PwXvcImage *image = &manifest.images[i];
        int in_fd, fd;

        if (!(units = realloc(units, (size_t)image->unit_count * sizeof(*units)))) {
            fail(error, error_size, "out of memory", NULL);
            goto failed;
        }
        if (read_all(units_fd, units, (size_t)image->unit_count * sizeof(*units), image->first_unit * 4)) {
            fail(error, error_size, PW_XVC_UNITS_NAME " is shorter than the manifest says", image->path);
            goto failed;
        }
        /* The units file is little-endian, as is the PS5; nothing to swap. */
        if (snprintf(path, sizeof(path), "%s/%s", host_root, image->path) >= (int)sizeof(path)) {
            fail(error, error_size, "path too long", image->path);
            goto failed;
        }
        if ((in_fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) {
            fail(error, error_size, "missing game file", image->path);
            goto failed;
        }
        if ((fd = ops->anonymous_fd(ops->opaque)) < 0) {
            close(in_fd);
            fail(error, error_size, "no anonymous memory for", image->path);
            goto failed;
        }
        out->fds[out->count++] = fd;
        if (pw_xvc_decrypt_image(in_fd, fd, image, units, &keys)) {
            int saved = errno;
            close(in_fd);
            fail(error, error_size, saved == EBADMSG ? "wrong content key or damaged file" : "cannot decrypt",
                 image->path);
            goto failed;
        }
        close(in_fd);
        if (append_entry(out, &used, fd, path)) {
            fail(error, error_size, "too many images for WINE_DLL_FILE_MAP", NULL);
            goto failed;
        }
        if (!strcmp(image->path, start)) entry_index = out->count - 1;
    }
    if (snprintf(out->stub, sizeof(out->stub), "%s/%s%s", host_root, start, PW_XVC_STUB_SUFFIX) >=
        (int)sizeof(out->stub)) {
        fail(error, error_size, "path too long", start);
        goto failed;
    }
    if (pw_xvc_write_stub(out->fds[entry_index], out->stub)) {
        fail(error, error_size, "cannot write the launch stub", strerror(errno));
        goto failed;
    }
    if (append_entry(out, &used, out->fds[entry_index], out->stub)) {
        fail(error, error_size, "too many images for WINE_DLL_FILE_MAP", NULL);
        goto failed;
    }
    pw_xvc_keys_clear(&keys);
    free(units);
    close(units_fd);
    return 0;

failed:
    pw_xvc_keys_clear(&keys);
    free(units);
    close(units_fd);
    pw_xvc_launch_close(out);
    return -1;
}
