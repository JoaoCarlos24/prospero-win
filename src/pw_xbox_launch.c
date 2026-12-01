/* SPDX-License-Identifier: LGPL-2.1-or-later */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pread, arc4random_buf and memfd on the host */
#endif
#include "pw_xbox_launch.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SEARCH_DEPTH = 8, KEY_TIMEOUT_MS = 20000 };

static int fail(char *error, size_t size, const char *what, const char *detail)
{
    if (error && size) snprintf(error, size, "%s%s%s", what, detail ? ": " : "", detail ? detail : "");
    return PW_XBOX_FAILED;
}

/* The nearest folder at or above the program that holds a manifest. */
static int find_root(const char *host_executable, char *root, size_t size)
{
    char candidate[PW_XVC_PATH_MAX + 64];
    char *slash;

    if (strlen(host_executable) >= size || host_executable[0] != '/') return -1;
    strcpy(root, host_executable);
    for (int depth = 0; depth < SEARCH_DEPTH; depth++) {
        struct stat st;

        if (!(slash = strrchr(root, '/')) || slash == root) return -1;
        *slash = 0;
        if (snprintf(candidate, sizeof(candidate), "%s/%s", root, PW_XVC_MANIFEST_NAME) >= (int)sizeof(candidate))
            return -1;
        if (!lstat(candidate, &st) && S_ISREG(st.st_mode)) return 0;
    }
    return -1;
}

void pw_xbox_launch_close(PwXboxLaunch *launch)
{
    if (!launch) return;
    pw_xbox_relay_stop(&launch->relay);
    pw_xvc_launch_close(&launch->images);
    launch->active = 0;
}

int pw_xbox_launch_prepare(PwXboxLaunch *launch, const char *host_executable, char *windows_executable,
                           size_t windows_size, const PwXboxLaunchOps *ops, char *error, size_t error_size)
{
    static PwXvcManifest manifest;
    PwXboxBridgeConfig config;
    PwXvcOps xvc_ops;
    unsigned char key[PW_XVC_KEY];
    const char *relative;
    size_t root_len;

    if (!launch || !host_executable || !windows_executable || !ops || !ops->anonymous_fd || !ops->set_env ||
        !ops->content_key)
        return fail(error, error_size, "invalid Microsoft Store launch request", NULL);
    memset(launch, 0, sizeof(*launch));
    if (find_root(host_executable, launch->root, sizeof(launch->root))) return PW_XBOX_NOT_XBOX;
    if (pw_xvc_manifest_load(launch->root, &manifest))
        return fail(error, error_size, "damaged " PW_XVC_MANIFEST_NAME "; export the game again", launch->root);
    root_len = strlen(launch->root);
    relative = host_executable + root_len + 1;
    if (!pw_xvc_manifest_find(&manifest, relative)) {
        /* A plain program of the package (a crash reporter, a redistributable)
         * runs as it is; Wine's normal path opens it. */
        return PW_XBOX_NOT_XBOX;
    }
    if (pw_xbox_bridge_config_load(launch->root, &config))
        return fail(error, error_size, "missing or damaged " PW_XBOX_BRIDGE_NAME
                    "; run the export on the phone with --bridge-host", NULL);
    if (ops->content_key(&config, manifest.content_id, key, KEY_TIMEOUT_MS, error, error_size))
        return PW_XBOX_FAILED;
    xvc_ops.anonymous_fd = ops->anonymous_fd;
    xvc_ops.opaque = ops->opaque;
    if (pw_xvc_launch_prepare(launch->root, relative, key, &xvc_ops, &launch->images, error, error_size)) {
        memset(key, 0, sizeof(key));
        return PW_XBOX_FAILED;
    }
    memset(key, 0, sizeof(key));
    if (pw_xbox_relay_start(&launch->relay, &config, error, error_size)) {
        pw_xvc_launch_close(&launch->images);
        return PW_XBOX_FAILED;
    }
    if (ops->set_env("WINE_DLL_FILE_MAP", launch->images.map) ||
        ops->set_env("XODUS_BRIDGE_PORT", launch->relay.port_text) ||
        ops->set_env("XODUS_BRIDGE_KEY", launch->relay.key)) {
        pw_xbox_launch_close(launch);
        return fail(error, error_size, "cannot set Wine's environment", NULL);
    }
    /* Z: is the host root in every bottle (pw_wine_launch_host_dir). */
    {
        size_t len = strlen(launch->images.stub);
        if (len + 3 > windows_size) {
            pw_xbox_launch_close(launch);
            return fail(error, error_size, "stub path too long", NULL);
        }
        windows_executable[0] = 'Z';
        windows_executable[1] = ':';
        for (size_t i = 0; i <= len; i++)
            windows_executable[2 + i] = launch->images.stub[i] == '/' ? '\\' : launch->images.stub[i];
    }
    {
        /* The companion copies XGameRuntime and its companions next to the
         * program it exported (the application directory Windows searches
         * first). */
        char runtime[PW_XVC_PATH_MAX * 2];
        const char *slash = strrchr(host_executable, '/');
        struct stat st;

        if (slash && snprintf(runtime, sizeof(runtime), "%.*s/xgameruntime.dll", (int)(slash - host_executable),
                              host_executable) < (int)sizeof(runtime) &&
            !stat(runtime, &st) && S_ISREG(st.st_mode))
            snprintf(launch->dll_overrides, sizeof(launch->dll_overrides), "%s", PW_XBOX_RUNTIME_OVERRIDES);
    }
    launch->active = 1;
    return PW_XBOX_READY;
}
