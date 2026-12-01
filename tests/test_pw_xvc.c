/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Host tests for pw_xvc. Linux only (memfd); links OpenSSL as the independent
 * XTS-AES reference. */
#define _GNU_SOURCE
#include "../src/pw_xvc.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void hex(const uint8_t *data, size_t size, char *out)
{
    for (size_t i = 0; i < size; i++) sprintf(out + 2 * i, "%02x", data[i]);
}

static int memfd(void *opaque)
{
    (void)opaque;
    return memfd_create("pw-xvc-test", MFD_CLOEXEC);
}

/* The vector Xodus checks against OpenSSL (msixvc crypt.rs). */
static void test_xodus_vector(void)
{
    uint8_t key[32], page[PW_XVC_PAGE], vduid[8], digest[32];
    char text[65];
    PwXvcKeys keys;

    memset(key, 178, 16);           /* tweak key */
    memset(key + 16, 22, 16);       /* data key */
    memset(page, 146, sizeof(page));
    memset(vduid, 222, sizeof(vduid));
    pw_xvc_encrypt_page(page, key, 1, vduid, 67);
    SHA256(page, sizeof(page), digest);
    hex(digest, 32, text);
    CHECK(!strcmp(text, "48dd83893608258ed7488c31c38dd6f6a94e7207d9b3c96eef7acde342b18f92"));
    pw_xvc_keys_init(&keys, key);
    pw_xvc_decrypt_page(page, &keys, 1, vduid, 67);
    for (size_t i = 0; i < sizeof(page); i++)
        if (page[i] != 146) { CHECK(!"round trip"); break; }
}

/* Random keys and tweaks against OpenSSL's AES-128-XTS. */
static void test_openssl_xts(void)
{
    for (int round = 0; round < 64; round++) {
        uint8_t key[32], plain[PW_XVC_PAGE], mine[PW_XVC_PAGE], theirs[PW_XVC_PAGE], iv[16], vduid[8];
        uint32_t unit = (uint32_t)rand() * 2654435761u, region = (uint32_t)rand();
        EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
        int len = 0;
        PwXvcKeys keys;

        for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)rand();
        for (size_t i = 0; i < sizeof(plain); i++) plain[i] = (uint8_t)rand();
        for (size_t i = 0; i < sizeof(vduid); i++) vduid[i] = (uint8_t)rand();
        if (!memcmp(key, key + 16, 16)) key[0] ^= 1;   /* OpenSSL refuses equal XTS halves */
        for (int i = 0; i < 4; i++) { iv[i] = (uint8_t)(unit >> 8 * i); iv[4 + i] = (uint8_t)(region >> 8 * i); }
        memcpy(iv + 8, vduid, 8);
        /* OpenSSL's XTS key is data key || tweak key; the package's is tweak || data. */
        uint8_t ossl_key[32];
        memcpy(ossl_key, key + 16, 16);
        memcpy(ossl_key + 16, key, 16);
        CHECK(EVP_EncryptInit_ex(ctx, EVP_aes_128_xts(), NULL, ossl_key, iv) == 1);
        CHECK(EVP_EncryptUpdate(ctx, theirs, &len, plain, sizeof(plain)) == 1 && len == (int)sizeof(plain));
        EVP_CIPHER_CTX_free(ctx);

        memcpy(mine, plain, sizeof(mine));
        pw_xvc_encrypt_page(mine, key, region, vduid, unit);
        CHECK(!memcmp(mine, theirs, sizeof(mine)));
        pw_xvc_keys_init(&keys, key);
        pw_xvc_decrypt_page(mine, &keys, region, vduid, unit);
        CHECK(!memcmp(mine, plain, sizeof(mine)));
    }
}

static const char good_manifest[] =
    "playden-xbox-manifest\t1\n"
    "content-id\t01234567-89ab-cdef-0123-456789abcdef\n"
    "entry\tDungeons/Binaries/WinGDK/Shipping.exe\n"
    "image\tDungeons/Binaries/WinGDK/Shipping.exe\t8193\t1\tdededededededede\t0\t3\n"
    "image\tDungeons.exe\t4096\t1f\t0011223344556677\t3\t1\n";

static void test_manifest(void)
{
    static PwXvcManifest m;
    static const char *bad[] = {
        "playden-xbox-manifest\t2\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\ta.exe\nimage\ta.exe\t1\t1\t0000000000000000\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\t../a.exe\nimage\t../a.exe\t1\t1\t0000000000000000\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\ta.exe\nimage\ta.exe\t4097\t1\t0000000000000000\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\tb.exe\nimage\ta.exe\t1\t1\t0000000000000000\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\ta.exe\nimage\ta.exe\t1\t1\t00000000000000zz\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\ta.exe\nimage\ta.exe\t1\t1\t0000000000000000\t0\t1\nfuture\tx\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\t/a.exe\nimage\t/a.exe\t1\t1\t0000000000000000\t0\t1\n",
        "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\ta\\b.exe\nimage\ta\\b.exe\t1\t1\t0000000000000000\t0\t1\n",
    };

    CHECK(!pw_xvc_manifest_parse(good_manifest, strlen(good_manifest), &m));
    CHECK(m.count == 2);
    CHECK(!strcmp(m.entry, "Dungeons/Binaries/WinGDK/Shipping.exe"));
    CHECK(m.images[0].length == 8193 && m.images[0].unit_count == 3 && m.images[0].region_id == 1);
    CHECK(m.images[1].region_id == 0x1f && m.images[1].vduid[7] == 0x77 && m.images[1].first_unit == 3);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(pw_xvc_manifest_parse(bad[i], strlen(bad[i]), &m) == -1);
}

/* A small but real-looking PE: MZ, e_lfanew, PE signature, SizeOfHeaders. */
static void fake_pe(uint8_t *image, size_t size)
{
    for (size_t i = 0; i < size; i++) image[i] = (uint8_t)(i * 7 + 3);
    memset(image, 0, 0x400);
    image[0] = 'M'; image[1] = 'Z';
    image[0x3c] = 0x80;
    memcpy(image + 0x80, "PE\0\0", 4);
    image[0x80 + 24 + 60] = 0x00; image[0x80 + 24 + 61] = 0x04;   /* SizeOfHeaders 0x400 */
}

static void write_file(const char *path, const void *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, data, size) == (ssize_t)size);
    close(fd);
}

static void test_launch(void)
{
    char root[] = "/tmp/pw-xvc-XXXXXX", path[1024], manifest[2048], error[256];
    enum { LEN = 3 * PW_XVC_PAGE + 123, PAGES = 4 };
    uint8_t key[32], vduid[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    uint32_t units[PAGES + 1] = { 0xdeadbeef, 900, 901, 902, 77 };
    static uint8_t plain[PAGES * PW_XVC_PAGE], cipher[PAGES * PW_XVC_PAGE], back[LEN], plain2[PW_XVC_PAGE];
    static PwXvcLaunch launch;
    PwXvcOps ops = { memfd, NULL };
    struct stat st;

    CHECK(mkdtemp(root) != NULL);
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)(i * 13 + 5);
    fake_pe(plain, LEN);
    memset(plain + LEN, 0, sizeof(plain) - LEN);
    /* Page i of the entry uses units[1 + i]: the launcher owns units[0]. */
    memcpy(cipher, plain, sizeof(cipher));
    for (int i = 0; i < PAGES; i++) pw_xvc_encrypt_page(cipher + i * PW_XVC_PAGE, key, 0x22, vduid, units[1 + i]);
    fake_pe(plain2, PW_XVC_PAGE);

    snprintf(path, sizeof(path), "%s/Game", root); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/Game/Shipping.exe", root); write_file(path, cipher, sizeof(cipher));
    {
        uint8_t helper[PW_XVC_PAGE];
        memcpy(helper, plain2, sizeof(helper));
        pw_xvc_encrypt_page(helper, key, 0x23, vduid, units[0]);
        snprintf(path, sizeof(path), "%s/Launcher.exe", root); write_file(path, helper, sizeof(helper));
    }
    snprintf(path, sizeof(path), "%s/%s", root, PW_XVC_UNITS_NAME); write_file(path, units, sizeof(units));
    snprintf(manifest, sizeof(manifest),
             "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\nentry\tGame/Shipping.exe\n"
             "image\tLauncher.exe\t4096\t23\t0102030405060708\t0\t1\n"
             "image\tGame/Shipping.exe\t%d\t22\t0102030405060708\t1\t4\n", LEN);
    snprintf(path, sizeof(path), "%s/%s", root, PW_XVC_MANIFEST_NAME); write_file(path, manifest, strlen(manifest));

    CHECK(!pw_xvc_launch_prepare(root, NULL, key, &ops, &launch, error, sizeof(error)));
    if (failures) fprintf(stderr, "prepare: %s\n", error);
    CHECK(launch.count == 2);
    CHECK(!fstat(launch.fds[1], &st) && st.st_size == LEN);
    CHECK(pread(launch.fds[1], back, LEN, 0) == LEN && !memcmp(back, plain, LEN));
    CHECK(pread(launch.fds[0], back, PW_XVC_PAGE, 0) == PW_XVC_PAGE && !memcmp(back, plain2, PW_XVC_PAGE));
    {
        char expect[2048];
        snprintf(expect, sizeof(expect), "%d:\\??\\Z:%s\\Launcher.exe|%d:\\??\\Z:%s\\Game\\Shipping.exe|%d:\\??\\Z:%s\\Game\\Shipping.exe.xodus-launch.exe",
                 launch.fds[0], root, launch.fds[1], root, launch.fds[1], root);
        for (char *p = expect; *p; p++) if (*p == '/') *p = '\\';
        CHECK(!strcmp(launch.map, expect));
        if (strcmp(launch.map, expect)) fprintf(stderr, "map:    %s\nexpect: %s\n", launch.map, expect);
    }
    /* Stub: headers only, sparse tail, same length. */
    CHECK(!stat(launch.stub, &st) && st.st_size == LEN);
    {
        int fd = open(launch.stub, O_RDONLY);
        CHECK(fd >= 0 && pread(fd, back, LEN, 0) == LEN);
        close(fd);
        CHECK(!memcmp(back, plain, 0x400));
        int zero = 1;
        for (size_t i = 0x400; i < LEN; i++) if (back[i]) { zero = 0; break; }
        CHECK(zero);
    }
    pw_xvc_launch_close(&launch);

    /* A wrong key is caught by the PE check and leaves nothing open. */
    key[5] ^= 0x40;
    CHECK(pw_xvc_launch_prepare(root, NULL, key, &ops, &launch, error, sizeof(error)) == -1);
    CHECK(strstr(error, "wrong content key") != NULL);
    CHECK(launch.count == 0);

    snprintf(path, sizeof(path), "rm -rf '%s'", root);
    CHECK(system(path) == 0);
}

int main(void)
{
    srand(1);
    test_xodus_vector();
    test_openssl_xts();
    test_manifest();
    test_launch();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("test_pw_xvc: ok");
    return 0;
}
