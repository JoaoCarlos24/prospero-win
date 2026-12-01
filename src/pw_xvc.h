/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef PROSPERO_WIN_PW_XVC_H
#define PROSPERO_WIN_PW_XVC_H
/*
 * Microsoft Store (MSIXVC) games installed by Xodus/Nexus (for example from
 * DroidDeck on Android) keep their executables encrypted on disk. A launch
 * asks the paired phone for the package's content key, decrypts those images
 * into anonymous shared memory and hands the descriptors to Wine through
 * WINE_DLL_FILE_MAP (wine patch 1045). Nothing decrypted is written to disk:
 * the launch stub next to the executable holds only its PE headers.
 *
 * The game folder carries two files written by the companion's export step:
 *   playden-xbox.manifest  text, one record per line (see pw_xvc_manifest_parse)
 *   playden-xbox.units     the XTS data unit of every page, little-endian u32
 */
#include <stddef.h>
#include <stdint.h>

enum {
    PW_XVC_PAGE = 4096,
    PW_XVC_KEY = 32,
    PW_XVC_MAX_IMAGES = 64,
    PW_XVC_PATH_MAX = 512,
    PW_XVC_CONTENT_ID = 37,
    PW_XVC_MAP_MAX = PW_XVC_MAX_IMAGES * (PW_XVC_PATH_MAX + 32),
};

typedef struct PwXvcImage {
    char path[PW_XVC_PATH_MAX];   /* relative to the game folder, '/' separated */
    uint64_t length;              /* plaintext length; the file holds whole pages */
    uint32_t region_id;
    uint8_t vduid[8];             /* tweak bytes 8..15, as the package stores them */
    uint64_t first_unit;          /* index of its first u32 in playden-xbox.units */
    uint32_t unit_count;          /* pages in the image */
} PwXvcImage;

typedef struct PwXvcManifest {
    char content_id[PW_XVC_CONTENT_ID];
    char entry[PW_XVC_PATH_MAX];  /* the image the game starts from */
    size_t count;
    PwXvcImage images[PW_XVC_MAX_IMAGES];
} PwXvcManifest;

typedef struct PwXvcKeys {
    uint8_t tweak[11 * 16];       /* AES-128 encryption schedule of key[0..16] */
    uint8_t data[11 * 16];        /* AES-128 decryption schedule of key[16..32] */
} PwXvcKeys;

/* Lines, '\n' separated, fields separated by one tab:
 *   playden-xbox-manifest\t1
 *   content-id\t<uuid>
 *   entry\t<path>
 *   image\t<path>\t<length>\t<region id, hex>\t<vduid, 16 hex>\t<first unit>\t<unit count>
 * Paths are relative, use '/', and never hold "." or ".." components.
 * Returns 0, or -1 for anything malformed (out is then undefined). */
int pw_xvc_manifest_parse(const char *text, size_t size, PwXvcManifest *out);
const PwXvcImage *pw_xvc_manifest_find(const PwXvcManifest *manifest, const char *path);

void pw_xvc_keys_init(PwXvcKeys *keys, const uint8_t key[PW_XVC_KEY]);
void pw_xvc_keys_clear(PwXvcKeys *keys);
/* XTS-AES-128 over one 4 KiB page, tweak = unit | region | vduid. */
void pw_xvc_decrypt_page(uint8_t page[PW_XVC_PAGE], const PwXvcKeys *keys, uint32_t region_id,
                         const uint8_t vduid[8], uint32_t unit);
/* For tests and the companion's self-check only. */
void pw_xvc_encrypt_page(uint8_t page[PW_XVC_PAGE], const uint8_t key[PW_XVC_KEY],
                         uint32_t region_id, const uint8_t vduid[8], uint32_t unit);

/* Decrypt image (whole pages read from in_fd) into out_fd, writing exactly
 * image->length bytes. units holds image->unit_count entries. The result must
 * start with a PE header ("MZ" ... "PE\0\0"), which catches a wrong key.
 * Returns 0, or -1 with errno set (EBADMSG for a wrong key or damaged file). */
int pw_xvc_decrypt_image(int in_fd, int out_fd, const PwXvcImage *image, const uint32_t *units,
                         const PwXvcKeys *keys);

/* Write the launch stub: the PE headers of the decrypted image in image_fd and
 * a sparse tail up to its length, so Wine can probe the file without the code
 * being stored. Returns 0, or -1 with errno set. */
int pw_xvc_write_stub(int image_fd, const char *stub_path);

typedef struct PwXvcOps {
    int (*anonymous_fd)(void *opaque);   /* shm_open(SHM_ANON) on the PS5, memfd on Linux */
    void *opaque;
} PwXvcOps;

typedef struct PwXvcLaunch {
    size_t count;
    int fds[PW_XVC_MAX_IMAGES];
    char stub[PW_XVC_PATH_MAX + 64];     /* host path Wine starts: <entry>.xodus-launch.exe */
    char map[PW_XVC_MAP_MAX];            /* WINE_DLL_FILE_MAP value */
} PwXvcLaunch;

#define PW_XVC_STUB_SUFFIX ".xodus-launch.exe"
#define PW_XVC_MANIFEST_NAME "playden-xbox.manifest"
#define PW_XVC_UNITS_NAME "playden-xbox.units"

/* host_root: the game folder as a host path ("/data/playden-games/x"). Decrypts
 * every image, writes the entry's stub and builds the map Wine reads: each
 * image under its own NT path ("\??\Z:\data\...\Game.exe") and the stub's
 * path pointing at the entry's descriptor. The descriptors stay open for Wine
 * (same process); pw_xvc_launch_close releases them after the game ends.
 * Returns 0, or -1 with a message in error. */
/* start: the image Wine starts, relative to host_root; NULL for the manifest's entry. */
int pw_xvc_launch_prepare(const char *host_root, const char *start, const uint8_t key[PW_XVC_KEY],
                          const PwXvcOps *ops, PwXvcLaunch *out, char *error, size_t error_size);
void pw_xvc_launch_close(PwXvcLaunch *launch);

/* Read <host_root>/playden-xbox.manifest. 0, or -1. */
int pw_xvc_manifest_load(const char *host_root, PwXvcManifest *out);
#endif
