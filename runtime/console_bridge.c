// Opt-in local test transport. Each client waits on its own socket thread, never
// on the game thread. Clients may pipeline lines, replies on one socket stay in order.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET Socket;
#define bad_socket INVALID_SOCKET
#define close_socket closesocket
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int Socket;
#define bad_socket (-1)
#define close_socket close
#define SEND_FLAGS MSG_NOSIGNAL
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "console.h"

enum { MAX_CLIENTS = 12, MAX_WIRE = 6 * CONSOLE_BATCH + 128 };
static atomic_uint clients;
static Socket listener;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    bool done, ok;
    uint64_t tick;
    char *text;
} Reply;

static void complete(void *user, bool ok, const char *text) {
    Reply *r = user;
    pthread_mutex_lock(&r->lock);
    r->text = strdup(text);
    r->ok = ok && r->text;
    r->tick = console_ticks();
    r->done = true;
    pthread_cond_signal(&r->wake);
    pthread_mutex_unlock(&r->lock);
}

static bool send_all(Socket fd, const char *p) {
    int n = (int)strlen(p);
    while (n) {
        int k = send(fd, p, n, SEND_FLAGS);
#ifndef _WIN32
        if (k < 0 && errno == EINTR) continue;
#endif
        if (k <= 0) return false;
        p += k;
        n -= k;
    }
    return true;
}

static bool request(const char *p, char *id, char *cmd) {
    p = console_spaces(p);
    if (*p++ != '{') return false;
    bool got_id = false, got_cmd = false;
    for (;;) {
        p = console_spaces(p);
        char key[8];
        if (!console_string(&p, key, sizeof key)) return false;
        p = console_spaces(p);
        if (*p++ != ':') return false;
        p = console_spaces(p);
        if (!strcmp(key, "cmd") && !got_cmd) {
            if (!console_string(&p, cmd, CONSOLE_BATCH + 1)) return false;
            got_cmd = true;
        } else if (!strcmp(key, "id") && !got_id) {
            const char *start = p;
            if (*p == '-') p++;
            size_t digits = strspn(p, "0123456789");
            if (!digits || digits > 20 || (digits > 1 && *p == '0')) return false;
            p += digits;
            memcpy(id, start, p - start);
            id[p - start] = 0;
            got_id = true;
        } else return false;
        p = console_spaces(p);
        if (*p++ != ',') break;
    }
    return got_cmd && got_id && p[-1] == '}' && !*console_spaces(p);
}

static bool answer(Socket fd, const char *line, char *cmd, Reply *r) {
    char id[24] = "null", header[128];
    r->done = false;
    if (!line) complete(r, false, "Request too large or contains a zero byte");
    else if (!request(line, id, cmd)) complete(r, false, "Expected JSON with integer id and string cmd");
    else console_submit(cmd, complete, r);
    pthread_mutex_lock(&r->lock);
    while (!r->done) pthread_cond_wait(&r->wake, &r->lock);
    pthread_mutex_unlock(&r->lock);

    snprintf(header, sizeof header, "{\"id\":%s,\"ok\":%s,\"tick\":%llu,\"%s\":", id,
             r->ok ? "true" : "false", (unsigned long long)r->tick, r->ok ? "result" : "error");
    char *quoted = NULL;
    const char *body = r->text;
    if (!r->ok) {
        size_t cap = body ? strlen(body) * 6 + 3 : 0;
        if (cap) quoted = malloc(cap);
        body = quoted && console_quote(quoted, cap, body) ? quoted : "\"Out of memory\"";
    }
    bool sent = send_all(fd, header) && send_all(fd, body) && send_all(fd, "}\n");
    free(quoted);
    free(r->text);
    if (r->ok && !strncmp(console_spaces(cmd), "quit", 4) && !*console_spaces(console_spaces(cmd) + 4)) {
        extern void console_quit(void);
        console_quit();
    }
    return sent;
}

static void *serve(void *arg) {
    Socket fd = (Socket)(uintptr_t)arg;
    Reply reply = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER};
    extern _Thread_local void *console_source;
    extern void console_pad_release(void *);
    console_source = &reply;
    char buf[8192], *line = malloc(MAX_WIRE + 1), *cmd = malloc(CONSOLE_BATCH + 1);
    size_t n = 0;
    bool discard = false;
    while (line && cmd) {
        int k = recv(fd, buf, sizeof buf, 0);
#ifndef _WIN32
        if (k < 0 && errno == EINTR) continue;
#endif
        if (k <= 0) break;
        for (int i = 0; i < k; i++) {
            if (buf[i] == '\n') {
                line[n] = 0;
                if (!answer(fd, discard ? NULL : line, cmd, &reply)) goto end;
                n = 0;
                discard = false;
            } else if (n == MAX_WIRE || !buf[i]) discard = true;
            else if (!discard) line[n++] = buf[i];
        }
    }
end:
    console_pad_release(&reply);
    free(cmd);
    free(line);
    pthread_cond_destroy(&reply.wake);
    pthread_mutex_destroy(&reply.lock);
    close_socket(fd);
    clients--;
    return NULL;
}

static bool launch(void *(*fn)(void *), void *arg) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, fn, arg)) return false;
    pthread_detach(thread);
    return true;
}

static void *accept_clients(void *unused) {
    (void)unused;
    for (;;) {
        Socket fd = accept(listener, NULL, NULL);
#ifndef _WIN32
        if (fd < 0 && errno == EINTR) continue;
#endif
        if (fd == bad_socket) return NULL;
        int yes = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&yes, sizeof yes);
        if (atomic_fetch_add(&clients, 1) >= MAX_CLIENTS || !launch(serve, (void *)(uintptr_t)fd)) {
            clients--;
            close_socket(fd);
        }
    }
}

void console_bridge_boot(void) {
    const char *port = getenv("CEUS_BRIDGE_PORT");
    if (!port || !*port) return;
    if (strlen(port) > 5 || port[strspn(port, "0123456789")] || atoi(port) > 65535) {
        fprintf(stderr, "[bridge] invalid port\n");
        return;
    }
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return;
#endif
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)atoi(port));
    socklen_t len = sizeof addr;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == bad_socket || bind(listener, (struct sockaddr *)&addr, len) ||
        listen(listener, MAX_CLIENTS) || getsockname(listener, (struct sockaddr *)&addr, &len) ||
        !launch(accept_clients, NULL)) {
        if (listener != bad_socket) close_socket(listener);
        fprintf(stderr, "[bridge] cannot listen\n");
        return;
    }
    fprintf(stderr, "[bridge] listening on 127.0.0.1:%u\n", (unsigned)ntohs(addr.sin_port));
    fflush(stderr);
}
