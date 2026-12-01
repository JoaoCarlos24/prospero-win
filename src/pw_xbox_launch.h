/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef PROSPERO_WIN_PW_XBOX_LAUNCH_H
#define PROSPERO_WIN_PW_XBOX_LAUNCH_H
/*
 * The per-game title's one call for a Microsoft Store game: when the program
 * it is about to start lies in a folder exported by the companion
 * (playden-xbox.manifest in it or a parent), ask the phone for the content
 * key, decrypt the images (pw_xvc), start the loopback relay for XGameRuntime
 * (pw_xbox_bridge), set Wine's variables and point the launch at the stub.
 * Any other game is left alone.
 */
#include <stddef.h>

#include "pw_xbox_bridge.h"
#include "pw_xvc.h"

typedef struct PwXboxLaunchOps {
    int (*anonymous_fd)(void *opaque);
    int (*set_env)(const char *name, const char *value);
    /* The content key: pw_xbox_bridge_content_key normally; tests replace it. */
    int (*content_key)(const PwXboxBridgeConfig *config, const char *content_id, unsigned char key[32],
                       int timeout_ms, char *error, size_t error_size);
    void *opaque;
} PwXboxLaunchOps;

typedef struct PwXboxLaunch {
    int active;
    char root[PW_XVC_PATH_MAX];
    PwXvcLaunch images;
    PwXboxRelay relay;
    /* Set when the companion copied Nexus's XGameRuntime DLLs beside the
     * program: Wine must load those instead of its builtins. Append it to
     * WINEDLLOVERRIDES. Empty otherwise. */
    char dll_overrides[128];
} PwXboxLaunch;

#define PW_XBOX_RUNTIME_OVERRIDES "xgameruntime,winhttp,wintypes,windows.web,twinapi.appcore=n,b"

enum { PW_XBOX_NOT_XBOX = 0, PW_XBOX_READY = 1, PW_XBOX_FAILED = -1 };

/* host_executable: the program's host path (already checked to exist).
 * windows_executable: the path Wine runs; on PW_XBOX_READY it is replaced by
 * the stub's "Z:\..." path. Returns PW_XBOX_NOT_XBOX, PW_XBOX_READY or
 * PW_XBOX_FAILED (message in error; the game must not start). */
int pw_xbox_launch_prepare(PwXboxLaunch *launch, const char *host_executable, char *windows_executable,
                           size_t windows_size, const PwXboxLaunchOps *ops, char *error, size_t error_size);
void pw_xbox_launch_close(PwXboxLaunch *launch);
#endif
