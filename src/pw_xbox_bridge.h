/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef PROSPERO_WIN_PW_XBOX_BRIDGE_H
#define PROSPERO_WIN_PW_XBOX_BRIDGE_H
/*
 * The Microsoft account never lives on the console. A phone on the same
 * network runs the companion ("xodus-cli playden-bridge", for example in
 * DroidDeck's terminal), which holds the sign-in and answers two requests:
 *
 *   'K' + content id (36 bytes)  -> the package's content key, fetched from
 *                                   Microsoft's licensing service for this
 *                                   launch (status 0 + 32 bytes), or status 1
 *                                   + u16 length + a message.
 *   'X'                          -> a byte pipe to the phone's xodus-service,
 *                                   which is what XGameRuntime talks to for
 *                                   sign-in, Store licenses and cloud saves.
 *
 * Every connection opens with the 64-character pairing key. The title runs a
 * relay on 127.0.0.1 with its own per-launch key, because XGameRuntime's TCP
 * mode (XODUS_BRIDGE_PORT / XODUS_BRIDGE_KEY) only ever connects to loopback.
 *
 * The pairing file, written by the companion's export step into the game
 * folder, is playden-xbox.bridge:
 *   host\t<phone address>
 *   port\t<port>
 *   key\t<64 hex characters>
 */
#include <stddef.h>
#include <stdint.h>

enum { PW_XBOX_KEY_TEXT = 64, PW_XBOX_HOST_MAX = 256 };

#define PW_XBOX_BRIDGE_NAME "playden-xbox.bridge"

typedef struct PwXboxBridgeConfig {
    char host[PW_XBOX_HOST_MAX];
    uint16_t port;
    char key[PW_XBOX_KEY_TEXT + 1];
} PwXboxBridgeConfig;

int pw_xbox_bridge_config_parse(const char *text, size_t size, PwXboxBridgeConfig *out);
int pw_xbox_bridge_config_load(const char *host_root, PwXboxBridgeConfig *out);

/* Ask the phone for the content key. timeout_ms bounds connect and reply.
 * 0, or -1 with a message in error. */
int pw_xbox_bridge_content_key(const PwXboxBridgeConfig *config, const char *content_id,
                               uint8_t key[32], int timeout_ms, char *error, size_t error_size);

typedef struct PwXboxRelay {
    int listener;
    uint16_t port;
    char key[PW_XBOX_KEY_TEXT + 1];   /* the loopback key XGameRuntime sends */
    char port_text[8];
    PwXboxBridgeConfig config;
    volatile int stop;
    int started;
} PwXboxRelay;

/* Listen on 127.0.0.1 and forward each authenticated connection to the
 * phone's 'X' pipe from a thread. Set XODUS_BRIDGE_PORT=relay->port_text and
 * XODUS_BRIDGE_KEY=relay->key in Wine's environment. 0, or -1. */
int pw_xbox_relay_start(PwXboxRelay *relay, const PwXboxBridgeConfig *config, char *error,
                        size_t error_size);
void pw_xbox_relay_stop(PwXboxRelay *relay);
#endif
