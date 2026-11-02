/* A very small HTTP/1.1 server for the dashboard. One request per connection. */
#ifndef TG_HTTP_H
#define TG_HTTP_H

#include <stddef.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} tg_buf;

void tg_buf_init(tg_buf *b, size_t cap);
void tg_buf_free(tg_buf *b);
void tg_buf_printf(tg_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Appends a JSON string with quotes and escapes. */
void tg_buf_json_str(tg_buf *b, const char *s);

typedef struct {
    int status;
    const char *content_type;
    tg_buf body;
} tg_http_response;

typedef void (*tg_http_handler)(const char *method, const char *path, tg_http_response *res, void *ctx);

/* Binds and listens. Returns a socket or a negative errno. */
int tg_http_listen(const char *addr, int port);
/* Serves requests forever on the listening socket. */
void tg_http_serve(int fd, tg_http_handler handler, void *ctx);

#endif
