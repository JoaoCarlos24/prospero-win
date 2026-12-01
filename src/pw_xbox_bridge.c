/* SPDX-License-Identifier: LGPL-2.1-or-later */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pread, arc4random_buf and memfd on the host */
#endif
#include "pw_xbox_bridge.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail(char *error, size_t size, const char *what, const char *detail)
{
    if (error && size) snprintf(error, size, "%s%s%s", what, detail ? ": " : "", detail ? detail : "");
    return -1;
}

static int is_hex_key(const char *text)
{
    if (strlen(text) != PW_XBOX_KEY_TEXT) return 0;
    for (const char *p = text; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

int pw_xbox_bridge_config_parse(const char *text, size_t size, PwXboxBridgeConfig *out)
{
    size_t pos = 0;
    int have = 0;

    if (!text || !out) return -1;
    memset(out, 0, sizeof(*out));
    while (pos < size) {
        const char *line = text + pos, *tab;
        const char *nl = memchr(line, '\n', size - pos);
        size_t len = nl ? (size_t)(nl - line) : size - pos, name, value;

        pos += len + (nl ? 1 : 0);
        if (len && line[len - 1] == '\r') len--;
        if (!len) continue;
        if (!(tab = memchr(line, '\t', len))) return -1;
        name = (size_t)(tab - line);
        value = len - name - 1;
        if (name == 4 && !memcmp(line, "host", 4)) {
            char host[PW_XBOX_HOST_MAX];
            struct in_addr address;
            if (!value || value >= sizeof(host) || (have & 1)) return -1;
            memcpy(host, tab + 1, value); host[value] = 0;
            if (inet_pton(AF_INET, host, &address) != 1) return -1;   /* the phone's IPv4 address */
            strcpy(out->host, host);
            have |= 1;
        } else if (name == 4 && !memcmp(line, "port", 4)) {
            unsigned long port = 0;
            if (!value || value > 5 || (have & 2)) return -1;
            for (size_t i = 0; i < value; i++) {
                if (tab[1 + i] < '0' || tab[1 + i] > '9') return -1;
                port = port * 10 + (unsigned long)(tab[1 + i] - '0');
            }
            if (!port || port > 65535) return -1;
            out->port = (uint16_t)port;
            have |= 2;
        } else if (name == 3 && !memcmp(line, "key", 3)) {
            if (value != PW_XBOX_KEY_TEXT || (have & 4)) return -1;
            memcpy(out->key, tab + 1, value); out->key[value] = 0;
            if (!is_hex_key(out->key)) return -1;
            have |= 4;
        } else {
            return -1;
        }
    }
    return have == 7 ? 0 : -1;
}

int pw_xbox_bridge_config_load(const char *host_root, PwXboxBridgeConfig *out)
{
    char path[1024], text[1024];
    ssize_t got;
    int fd;

    if (snprintf(path, sizeof(path), "%s/%s", host_root, PW_XBOX_BRIDGE_NAME) >= (int)sizeof(path)) return -1;
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return -1;
    got = read(fd, text, sizeof(text));
    close(fd);
    if (got <= 0 || got == (ssize_t)sizeof(text)) return -1;
    return pw_xbox_bridge_config_parse(text, (size_t)got, out);
}

/* ---- sockets ---- */

static int wait_for(int fd, short events, int timeout_ms)
{
    struct pollfd p = { fd, events, 0 };
    int r;

    do r = poll(&p, 1, timeout_ms); while (r < 0 && errno == EINTR);
    if (r == 0) errno = ETIMEDOUT;
    return r > 0 ? 0 : -1;
}

static int send_all(int fd, const void *data, size_t size, int timeout_ms)
{
    const uint8_t *p = data;

    while (size) {
        ssize_t put;
        if (timeout_ms >= 0 && wait_for(fd, POLLOUT, timeout_ms)) return -1;
        put = send(fd, p, size, 0);
        if (put < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (put <= 0) return -1;
        p += put; size -= (size_t)put;
    }
    return 0;
}

static int recv_all(int fd, void *data, size_t size, int timeout_ms)
{
    uint8_t *p = data;

    while (size) {
        ssize_t got;
        if (timeout_ms >= 0 && wait_for(fd, POLLIN, timeout_ms)) return -1;
        got = recv(fd, p, size, 0);
        if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (got <= 0) {
            if (!got) errno = ECONNRESET;
            return -1;
        }
        p += got; size -= (size_t)got;
    }
    return 0;
}

static int connect_phone(const PwXboxBridgeConfig *config, int timeout_ms)
{
    struct sockaddr_in address = { 0 };
    int fd, flags, one = 1, err = 0;
    socklen_t len = sizeof(err);

    address.sin_family = AF_INET;
    address.sin_port = htons(config->port);
    if (inet_pton(AF_INET, config->host, &address.sin_addr) != 1) { errno = EINVAL; return -1; }
    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address))) {
        if (errno != EINPROGRESS || wait_for(fd, POLLOUT, timeout_ms) ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) || err) {
            if (err) errno = err;
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    return fd;
}

int pw_xbox_bridge_content_key(const PwXboxBridgeConfig *config, const char *content_id,
                               uint8_t key[32], int timeout_ms, char *error, size_t error_size)
{
    uint8_t request[PW_XBOX_KEY_TEXT + 1 + 36], status;
    int fd;

    if (!config || !content_id || strlen(content_id) != 36 || !key)
        return fail(error, error_size, "invalid content key request", NULL);
    if ((fd = connect_phone(config, timeout_ms)) < 0)
        return fail(error, error_size, "the phone's bridge does not answer (same Wi-Fi? bridge running?)",
                    strerror(errno));
    memcpy(request, config->key, PW_XBOX_KEY_TEXT);
    request[PW_XBOX_KEY_TEXT] = 'K';
    memcpy(request + PW_XBOX_KEY_TEXT + 1, content_id, 36);
    if (send_all(fd, request, sizeof(request), timeout_ms) || recv_all(fd, &status, 1, timeout_ms)) {
        close(fd);
        return fail(error, error_size, "the phone's bridge closed the connection", strerror(errno));
    }
    if (status == 0) {
        int r = recv_all(fd, key, 32, timeout_ms);
        close(fd);
        return r ? fail(error, error_size, "truncated content key", NULL) : 0;
    }
    {
        uint8_t size[2];
        char message[512] = "unknown error";
        if (!recv_all(fd, size, 2, timeout_ms)) {
            size_t n = (size_t)size[0] | (size_t)size[1] << 8;
            if (n >= sizeof(message)) n = sizeof(message) - 1;
            if (!recv_all(fd, message, n, timeout_ms)) message[n] = 0;
        }
        close(fd);
        return fail(error, error_size, "the phone refused the license", message);
    }
}

/* ---- loopback relay ---- */

typedef struct Pipe {
    PwXboxRelay *relay;
    int local;
} Pipe;

static int keys_equal(const char *a, const char *b, size_t size)
{
    unsigned char diff = 0;
    for (size_t i = 0; i < size; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

static void pump(int a, int b, volatile int *stop)
{
    uint8_t buffer[16384];
    struct pollfd p[2] = { { a, POLLIN, 0 }, { b, POLLIN, 0 } };

    while (!*stop) {
        int r = poll(p, 2, 500);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return;
        for (int i = 0; i < 2; i++) {
            if (!p[i].revents) continue;
            ssize_t got = recv(p[i].fd, buffer, sizeof(buffer), 0);
            if (got <= 0 || send_all(p[1 - i].fd, buffer, (size_t)got, 30000)) return;
        }
    }
}

static void *pipe_thread(void *opaque)
{
    Pipe *pipe = opaque;
    char key[PW_XBOX_KEY_TEXT];
    int remote = -1;

    if (!recv_all(pipe->local, key, sizeof(key), 10000) &&
        keys_equal(key, pipe->relay->key, sizeof(key)) &&
        (remote = connect_phone(&pipe->relay->config, 10000)) >= 0) {
        uint8_t hello[PW_XBOX_KEY_TEXT + 1];
        memcpy(hello, pipe->relay->config.key, PW_XBOX_KEY_TEXT);
        hello[PW_XBOX_KEY_TEXT] = 'X';
        if (!send_all(remote, hello, sizeof(hello), 10000)) pump(pipe->local, remote, &pipe->relay->stop);
    }
    if (remote >= 0) close(remote);
    close(pipe->local);
    free(pipe);
    return NULL;
}

static void *accept_thread(void *opaque)
{
    PwXboxRelay *relay = opaque;

    while (!relay->stop) {
        pthread_t thread;
        Pipe *pipe;
        int fd;

        if (wait_for(relay->listener, POLLIN, 500)) continue;
        if ((fd = accept(relay->listener, NULL, NULL)) < 0) continue;
        if (!(pipe = malloc(sizeof(*pipe)))) { close(fd); continue; }
        pipe->relay = relay;
        pipe->local = fd;
        if (pthread_create(&thread, NULL, pipe_thread, pipe)) { close(fd); free(pipe); continue; }
        pthread_detach(thread);
    }
    return NULL;
}

int pw_xbox_relay_start(PwXboxRelay *relay, const PwXboxBridgeConfig *config, char *error,
                        size_t error_size)
{
    static const char digits[] = "0123456789abcdef";
    struct sockaddr_in address = { 0 };
    socklen_t len = sizeof(address);
    uint8_t random[PW_XBOX_KEY_TEXT / 2];
    pthread_t thread;

    if (!relay || !config) return fail(error, error_size, "invalid relay request", NULL);
    memset(relay, 0, sizeof(*relay));
    relay->listener = -1;
    relay->config = *config;
    arc4random_buf(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); i++) {
        relay->key[2 * i] = digits[random[i] >> 4];
        relay->key[2 * i + 1] = digits[random[i] & 15];
    }
    memset(random, 0, sizeof(random));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if ((relay->listener = socket(AF_INET, SOCK_STREAM, 0)) < 0 ||
        bind(relay->listener, (struct sockaddr *)&address, sizeof(address)) ||
        listen(relay->listener, 16) ||
        getsockname(relay->listener, (struct sockaddr *)&address, &len)) {
        int saved = errno;
        if (relay->listener >= 0) close(relay->listener);
        relay->listener = -1;
        return fail(error, error_size, "cannot open the loopback relay", strerror(saved));
    }
    relay->port = ntohs(address.sin_port);
    snprintf(relay->port_text, sizeof(relay->port_text), "%u", relay->port);
    if (pthread_create(&thread, NULL, accept_thread, relay)) {
        close(relay->listener);
        relay->listener = -1;
        return fail(error, error_size, "cannot start the relay thread", NULL);
    }
    pthread_detach(thread);
    relay->started = 1;
    return 0;
}

void pw_xbox_relay_stop(PwXboxRelay *relay)
{
    if (!relay || !relay->started) return;
    relay->stop = 1;
    /* The accept thread polls every 500 ms; the listener closes with the title. */
}
