/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Host tests for pw_xbox_launch with a fake phone key source. */
#define _GNU_SOURCE
#include "../src/pw_xbox_launch.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static unsigned char the_key[32];
static char asked_for[64];
static int key_calls;

static int memfd(void *opaque) { (void)opaque; return memfd_create("pw-xbox-launch", MFD_CLOEXEC); }
static int set_env(const char *name, const char *value) { return setenv(name, value, 1); }
static int fake_key(const PwXboxBridgeConfig *config, const char *content_id, unsigned char key[32], int timeout_ms,
                    char *error, size_t error_size)
{
    (void)config; (void)timeout_ms; (void)error; (void)error_size;
    key_calls++;
    snprintf(asked_for, sizeof(asked_for), "%s", content_id);
    memcpy(key, the_key, 32);
    return 0;
}

static void write_file(const char *path, const void *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, data, size) == (ssize_t)size);
    close(fd);
}

int main(void)
{
    char root[] = "/tmp/pw-xbox-launch-XXXXXX", path[1024], exe[1024], windows[1024], error[256];
    static unsigned char plain[2 * PW_XVC_PAGE], cipher[2 * PW_XVC_PAGE];
    static PwXboxLaunch launch;
    const uint8_t vduid[8] = { 9, 9, 9, 9, 1, 2, 3, 4 };
    const uint32_t units[2] = { 41, 42 };
    PwXboxLaunchOps ops = { memfd, set_env, fake_key, NULL };
    const char *map;

    for (int i = 0; i < 32; i++) the_key[i] = (unsigned char)(200 - i);
    for (size_t i = 0; i < sizeof(plain); i++) plain[i] = (unsigned char)(i * 3);
    memset(plain, 0, 0x200);
    plain[0] = 'M'; plain[1] = 'Z'; plain[0x3c] = 0x40;
    memcpy(plain + 0x40, "PE\0\0", 4);
    plain[0x40 + 24 + 60 + 1] = 0x02;   /* SizeOfHeaders 0x200 */
    memcpy(cipher, plain, sizeof(cipher));
    for (int i = 0; i < 2; i++) pw_xvc_encrypt_page(cipher + i * PW_XVC_PAGE, the_key, 5, vduid, units[i]);

    CHECK(mkdtemp(root) != NULL);
    snprintf(path, sizeof(path), "%s/Binaries", root); mkdir(path, 0755);
    snprintf(exe, sizeof(exe), "%s/Binaries/Game.exe", root); write_file(exe, cipher, sizeof(cipher));
    snprintf(path, sizeof(path), "%s/Binaries/CrashReport.exe", root); write_file(path, plain, sizeof(plain));
    snprintf(path, sizeof(path), "%s/%s", root, PW_XVC_UNITS_NAME); write_file(path, units, sizeof(units));
    snprintf(path, sizeof(path), "%s/%s", root, PW_XVC_MANIFEST_NAME);
    {
        char text[512];
        snprintf(text, sizeof(text), "playden-xbox-manifest\t1\ncontent-id\t01234567-89ab-cdef-0123-456789abcdef\n"
                 "entry\tBinaries/Game.exe\nimage\tBinaries/Game.exe\t%u\t5\t0909090901020304\t0\t2\n",
                 (unsigned)sizeof(plain));
        write_file(path, text, strlen(text));
    }

    /* Without the pairing file the launch refuses, before asking anyone. */
    strcpy(windows, "C:\\whatever.exe");
    CHECK(pw_xbox_launch_prepare(&launch, exe, windows, sizeof(windows), &ops, error, sizeof(error)) == PW_XBOX_FAILED);
    CHECK(strstr(error, PW_XBOX_BRIDGE_NAME) != NULL && key_calls == 0);

    snprintf(path, sizeof(path), "%s/%s", root, PW_XBOX_BRIDGE_NAME);
    {
        static const char text[] =
            "host\t192.168.1.50\nport\t47990\nkey\t00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n";
        write_file(path, text, strlen(text));
    }
    CHECK(pw_xbox_launch_prepare(&launch, exe, windows, sizeof(windows), &ops, error, sizeof(error)) == PW_XBOX_READY);
    if (failures) fprintf(stderr, "error: %s\n", error);
    CHECK(key_calls == 1 && !strcmp(asked_for, "01234567-89ab-cdef-0123-456789abcdef"));
    {
        char expect[1024];
        snprintf(expect, sizeof(expect), "Z:%s/Binaries/Game.exe" PW_XVC_STUB_SUFFIX, root);
        for (char *p = expect; *p; p++) if (*p == '/') *p = '\\';
        CHECK(!strcmp(windows, expect));
    }
    CHECK((map = getenv("WINE_DLL_FILE_MAP")) && strstr(map, "\\Binaries\\Game.exe|") != NULL);
    CHECK(getenv("XODUS_BRIDGE_PORT") && atoi(getenv("XODUS_BRIDGE_PORT")) > 0);
    CHECK(getenv("XODUS_BRIDGE_KEY") && strlen(getenv("XODUS_BRIDGE_KEY")) == 64);
    {
        unsigned char back[sizeof(plain)];
        CHECK(pread(launch.images.fds[0], back, sizeof(back), 0) == (ssize_t)sizeof(back) &&
              !memcmp(back, plain, sizeof(back)));
    }
    CHECK(launch.dll_overrides[0] == 0);   /* no XGameRuntime beside it yet */
    pw_xbox_launch_close(&launch);
    snprintf(path, sizeof(path), "%s/Binaries/xgameruntime.dll", root); write_file(path, "MZ", 2);
    CHECK(pw_xbox_launch_prepare(&launch, exe, windows, sizeof(windows), &ops, error, sizeof(error)) == PW_XBOX_READY);
    CHECK(!strcmp(launch.dll_overrides, PW_XBOX_RUNTIME_OVERRIDES));
    pw_xbox_launch_close(&launch);

    /* A plain program in the package, and a game elsewhere, are not touched. */
    snprintf(path, sizeof(path), "%s/Binaries/CrashReport.exe", root);
    CHECK(pw_xbox_launch_prepare(&launch, path, windows, sizeof(windows), &ops, error, sizeof(error)) ==
          PW_XBOX_NOT_XBOX);
    CHECK(pw_xbox_launch_prepare(&launch, "/nonexistent/steam/Game.exe", windows, sizeof(windows), &ops, error,
                                 sizeof(error)) == PW_XBOX_NOT_XBOX);
    CHECK(key_calls == 2);

    snprintf(path, sizeof(path), "rm -rf '%s'", root);
    CHECK(system(path) == 0);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("test_pw_xbox_launch: ok");
    return 0;
}
