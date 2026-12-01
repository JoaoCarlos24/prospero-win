/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Host tests for pw_xbox_bridge against a fake phone. */
#define _GNU_SOURCE
#include "../src/pw_xbox_bridge.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static const char pairing[] = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
static const char content_id[] = "01234567-89ab-cdef-0123-456789abcdef";
static int phone_listener;
static uint16_t phone_port;

static int recv_n(int fd, void *data, size_t size)
{
    uint8_t *p = data;
    while (size) {
        ssize_t got = recv(fd, p, size, 0);
        if (got <= 0) return -1;
        p += got; size -= (size_t)got;
    }
    return 0;
}

/* The phone: 'K' answers a fixed key for content_id and refuses others; 'X' echoes. */
static void *phone(void *unused)
{
    (void)unused;
    for (;;) {
        char key[64];
        uint8_t op;
        int fd = accept(phone_listener, NULL, NULL);
        if (fd < 0) return NULL;
        if (recv_n(fd, key, 64) || memcmp(key, pairing, 64) || recv_n(fd, &op, 1)) { close(fd); continue; }
        if (op == 'K') {
            char id[37] = { 0 };
            if (!recv_n(fd, id, 36)) {
                if (!strcmp(id, content_id)) {
                    uint8_t reply[33] = { 0 };
                    for (int i = 0; i < 32; i++) reply[1 + i] = (uint8_t)(i + 100);
                    send(fd, reply, sizeof(reply), 0);
                } else {
                    static const char msg[] = "not owned";
                    uint8_t head[3] = { 1, sizeof(msg) - 1, 0 };
                    send(fd, head, 3, 0);
                    send(fd, msg, sizeof(msg) - 1, 0);
                }
            }
        } else if (op == 'X') {
            uint8_t buffer[4096];
            ssize_t got;
            while ((got = recv(fd, buffer, sizeof(buffer), 0)) > 0) send(fd, buffer, (size_t)got, 0);
        }
        close(fd);
    }
}

static void test_config(void)
{
    PwXboxBridgeConfig config;
    char text[256];

    snprintf(text, sizeof(text), "host\t192.168.0.20\nport\t47990\nkey\t%s\n", pairing);
    CHECK(!pw_xbox_bridge_config_parse(text, strlen(text), &config));
    CHECK(config.port == 47990 && !strcmp(config.host, "192.168.0.20"));
    snprintf(text, sizeof(text), "host\tphone.local\nport\t47990\nkey\t%s\n", pairing);
    CHECK(pw_xbox_bridge_config_parse(text, strlen(text), &config) == -1);
    snprintf(text, sizeof(text), "host\t192.168.0.20\nport\t70000\nkey\t%s\n", pairing);
    CHECK(pw_xbox_bridge_config_parse(text, strlen(text), &config) == -1);
    snprintf(text, sizeof(text), "host\t192.168.0.20\nport\t47990\nkey\tABC\n");
    CHECK(pw_xbox_bridge_config_parse(text, strlen(text), &config) == -1);
    snprintf(text, sizeof(text), "host\t192.168.0.20\nport\t47990\n");
    CHECK(pw_xbox_bridge_config_parse(text, strlen(text), &config) == -1);
}

int main(void)
{
    struct sockaddr_in address = { 0 };
    socklen_t len = sizeof(address);
    PwXboxBridgeConfig config = { "127.0.0.1", 0, { 0 } };
    static PwXboxRelay relay;
    uint8_t key[32];
    char error[256];
    pthread_t thread;

    test_config();

    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    phone_listener = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(phone_listener, (struct sockaddr *)&address, sizeof(address)) && !listen(phone_listener, 8));
    CHECK(!getsockname(phone_listener, (struct sockaddr *)&address, &len));
    phone_port = ntohs(address.sin_port);
    pthread_create(&thread, NULL, phone, NULL);
    config.port = phone_port;
    strcpy(config.key, pairing);

    CHECK(!pw_xbox_bridge_content_key(&config, content_id, key, 5000, error, sizeof(error)));
    CHECK(key[0] == 100 && key[31] == 131);
    CHECK(pw_xbox_bridge_content_key(&config, "11111111-89ab-cdef-0123-456789abcdef", key, 5000, error,
                                     sizeof(error)) == -1);
    CHECK(strstr(error, "not owned") != NULL);

    /* XGameRuntime's side of the relay: loopback key, then its own bytes. */
    CHECK(!pw_xbox_relay_start(&relay, &config, error, sizeof(error)));
    CHECK(strlen(relay.key) == 64 && atoi(relay.port_text) == relay.port);
    {
        struct sockaddr_in local = { 0 };
        char reply[11] = { 0 };
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        local.sin_family = AF_INET;
        local.sin_port = htons(relay.port);
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(!connect(fd, (struct sockaddr *)&local, sizeof(local)));
        CHECK(send(fd, relay.key, 64, 0) == 64 && send(fd, "hello xodus", 11, 0) == 11);
        CHECK(!recv_n(fd, reply, 11) && !memcmp(reply, "hello xodus", 11));
        close(fd);
    }
    {
        /* A wrong loopback key gets nothing through. */
        struct sockaddr_in local = { 0 };
        char wrong[64], byte;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        memset(wrong, 'a', sizeof(wrong));
        local.sin_family = AF_INET;
        local.sin_port = htons(relay.port);
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(!connect(fd, (struct sockaddr *)&local, sizeof(local)));
        CHECK(send(fd, wrong, 64, 0) == 64 && send(fd, "x", 1, 0) == 1);
        CHECK(recv(fd, &byte, 1, 0) <= 0);
        close(fd);
    }
    pw_xbox_relay_stop(&relay);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("test_pw_xbox_bridge: ok");
    return 0;
}
