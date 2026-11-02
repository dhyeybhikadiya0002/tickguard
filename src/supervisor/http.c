#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

void tg_buf_init(tg_buf *b, size_t cap) {
    b->data = malloc(cap);
    b->cap = b->data ? cap : 0;
    b->len = 0;
    if (b->data) b->data[0] = 0;
}

void tg_buf_free(tg_buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static int grow(tg_buf *b, size_t need) {
    if (b->len + need + 1 <= b->cap) return 1;
    size_t cap = b->cap ? b->cap : 1024;
    while (b->len + need + 1 > cap)
        cap *= 2;
    char *p = realloc(b->data, cap);
    if (!p) return 0;
    b->data = p;
    b->cap = cap;
    return 1;
}

void tg_buf_printf(tg_buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0 && grow(b, (size_t)n)) {
        vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

void tg_buf_json_str(tg_buf *b, const char *s) {
    tg_buf_printf(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            tg_buf_printf(b, "\\%c", c);
        else if (c < 0x20)
            tg_buf_printf(b, "\\u%04x", c);
        else
            tg_buf_printf(b, "%c", c);
    }
    tg_buf_printf(b, "\"");
}

int tg_http_listen(const char *addr, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -errno;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) {
        close(fd);
        return -EINVAL;
    }
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

static const char *reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    default: return "Error";
    }
}

static void write_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

void tg_http_serve(int fd, tg_http_handler handler, void *ctx) {
    char req[4096];
    for (;;) {
        int c = accept(fd, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            usleep(10000);
            continue;
        }
        struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

        size_t len = 0;
        while (len < sizeof req - 1) {
            ssize_t n = recv(c, req + len, sizeof req - 1 - len, 0);
            if (n <= 0) break;
            len += (size_t)n;
            req[len] = 0;
            if (strstr(req, "\r\n\r\n")) break;
        }
        req[len] = 0;

        char method[8] = {0}, path[256] = {0};
        tg_http_response res = {.status = 400, .content_type = "text/plain"};
        tg_buf_init(&res.body, 4096);
        if (sscanf(req, "%7s %255s", method, path) == 2) {
            res.status = 404;
            handler(method, path, &res, ctx);
        }

        char head[256];
        int hn = snprintf(head, sizeof head,
                          "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                          "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                          res.status, reason(res.status), res.content_type, res.body.len);
        write_all(c, head, (size_t)hn);
        write_all(c, res.body.data, res.body.len);
        tg_buf_free(&res.body);
        close(c);
    }
}
