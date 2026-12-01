/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Decrypts the game folder written by the companion's Rust test
 * (msixvc launch_image_plan_reproduces_the_tweak_inputs with
 * PLAYDEN_XVC_INTEROP_DIR) and compares with its plaintext. */
#define _GNU_SOURCE
#include "../src/pw_xvc.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int memfd(void *opaque)
{
    (void)opaque;
    return memfd_create("pw-xvc-interop", MFD_CLOEXEC);
}

static unsigned char *slurp(const char *dir, const char *name, size_t *size)
{
    char path[1024];
    struct stat st;
    unsigned char *data;
    int fd;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if ((fd = open(path, O_RDONLY)) < 0 || fstat(fd, &st)) return NULL;
    data = malloc((size_t)st.st_size + 1);
    if (data && read(fd, data, (size_t)st.st_size) != st.st_size) { free(data); data = NULL; }
    close(fd);
    *size = (size_t)st.st_size;
    return data;
}

int main(int argc, char **argv)
{
    static PwXvcLaunch launch;
    PwXvcOps ops = { memfd, NULL };
    size_t key_size, expected_size;
    unsigned char *key, *expected, *actual;
    char error[256];
    struct stat st;

    if (argc != 2) return 2;
    key = slurp(argv[1], "key.bin", &key_size);
    expected = slurp(argv[1], "expected.bin", &expected_size);
    if (!key || key_size != 32 || !expected) { fprintf(stderr, "fixture missing\n"); return 1; }
    if (pw_xvc_launch_prepare(argv[1], NULL, key, &ops, &launch, error, sizeof(error))) {
        fprintf(stderr, "prepare: %s\n", error);
        return 1;
    }
    if (fstat(launch.fds[0], &st) || (size_t)st.st_size != expected_size) { fprintf(stderr, "size\n"); return 1; }
    actual = malloc(expected_size);
    if (pread(launch.fds[0], actual, expected_size, 0) != (ssize_t)expected_size ||
        memcmp(actual, expected, expected_size)) {
        fprintf(stderr, "plaintext differs from the Rust implementation\n");
        return 1;
    }
    pw_xvc_launch_close(&launch);
    free(actual);
    free(expected);
    free(key);
    puts("test_pw_xvc_interop: ok (Rust plan + C XTS agree)");
    return 0;
}
