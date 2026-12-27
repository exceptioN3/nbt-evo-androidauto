/* TCP transport for NBT EVO Android Auto:
 *   - Wireless Android Auto (head unit listens on TCP 5277, or connects to phone)
 *   - Android Auto Head Unit Server (adb forward tcp:5277 tcp:5277)
 *   - Linux host integration testing
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include "aa_transport.h"

static int g_sock = -1;
static int g_listen = -1;

static int tcp_send(void *ctx, const unsigned char *b, int n) {
    int fd = *(int *)ctx;
    int done = 0;
    while (done < n) {
        ssize_t w = send(fd, b + done, (size_t)(n - done), 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (int)w;
    }
    return done;
}

static int tcp_recv(void *ctx, unsigned char *b, int n, int timeout_ms) {
    int fd = *(int *)ctx;
    struct pollfd pfd;
    int pr;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    pr = poll(&pfd, 1, timeout_ms);
    if (pr == 0) return 0;
    if (pr < 0) return (errno == EINTR) ? 0 : -1;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        if (!(pfd.revents & POLLIN)) return -1;
    }
    {
        ssize_t r = recv(fd, b, (size_t)n, 0);
        if (r < 0) return (errno == EINTR || errno == EAGAIN) ? 0 : -1;
        if (r == 0) return -1; /* EOF */
        return (int)r;
    }
}

static void tune_socket(int fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

int evo_tcp_open(const char *host, int port, aa_log_fn lg, aa_status_fn st,
                 int wait_s, volatile int *stop_flag, aa_transport_t *t,
                 char *desc_out, size_t desc_cap) {
    struct sockaddr_in addr;
    int elapsed_ms = 0;
    int limit_ms = (wait_s > 0 ? wait_s : 30) * 1000;

    evo_tcp_close();
    if (port <= 0) port = 5277;

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);

    if (host && host[0]) {
        /* Client mode: connect to host:port */
        if (inet_aton(host, &addr.sin_addr) == 0) {
            if (lg) lg("TCP invalid IPv4 address '%s'", host);
            return -1;
        }
        if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "tcp:%s:%d", host, port);
        if (st) st("AA: connecting over TCP...");
        while (elapsed_ms < limit_ms) {
            int s;
            if (stop_flag && *stop_flag) return -4;
            s = socket(AF_INET, SOCK_STREAM, 0);
            if (s < 0) return -1;
            if (connect(s, (struct sockaddr *)&addr, sizeof addr) == 0) {
                tune_socket(s);
                g_sock = s;
                t->ctx  = &g_sock;
                t->send = tcp_send;
                t->recv = tcp_recv;
                if (lg) lg("TCP connected to %s:%d", host, port);
                return 0;
            }
            close(s);
            usleep(250000);
            elapsed_ms += 250;
        }
        if (lg) lg("TCP connect timeout %s:%d", host, port);
        return -2;
    } else {
        /* Server mode: listen on 0.0.0.0:port (Wireless AA / phone-initiated) */
        int one = 1;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        g_listen = socket(AF_INET, SOCK_STREAM, 0);
        if (g_listen < 0) return -1;
        setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(g_listen, (struct sockaddr *)&addr, sizeof addr) != 0 ||
            listen(g_listen, 1) != 0) {
            if (lg) lg("TCP bind/listen port %d failed: %s", port, strerror(errno));
            evo_tcp_close();
            return -1;
        }
        if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "tcp-listen:%d", port);
        if (lg) lg("TCP listening on port %d", port);
        if (st) st("AA: waiting on TCP...");
        while (elapsed_ms < limit_ms) {
            struct pollfd pfd;
            int pr;
            if (stop_flag && *stop_flag) { evo_tcp_close(); return -4; }
            pfd.fd = g_listen;
            pfd.events = POLLIN;
            pfd.revents = 0;
            pr = poll(&pfd, 1, 200);
            if (pr > 0 && (pfd.revents & POLLIN)) {
                struct sockaddr_in peer;
                socklen_t plen = sizeof peer;
                int c = accept(g_listen, (struct sockaddr *)&peer, &plen);
                if (c >= 0) {
                    tune_socket(c);
                    g_sock = c;
                    close(g_listen);
                    g_listen = -1;
                    t->ctx  = &g_sock;
                    t->send = tcp_send;
                    t->recv = tcp_recv;
                    if (lg) lg("TCP peer connected %s:%d", inet_ntoa(peer.sin_addr), (int)ntohs(peer.sin_port));
                    return 0;
                }
            }
            elapsed_ms += 200;
        }
        if (lg) lg("TCP accept timeout on port %d", port);
        evo_tcp_close();
        return -2;
    }
}

void evo_tcp_close(void) {
    if (g_sock >= 0)   { close(g_sock);   g_sock = -1; }
    if (g_listen >= 0) { close(g_listen); g_listen = -1; }
}
