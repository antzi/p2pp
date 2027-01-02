#ifndef P2PP_UTP_H
#define P2PP_UTP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Thin C wrapper around the vendored libutp (BEP-29) library. */

typedef struct p2pp_utp_ctx p2pp_utp_ctx_t;
typedef struct p2pp_utp_conn p2pp_utp_conn_t;

enum {
    P2PP_UTP_STATE_CONNECT = 1,
    P2PP_UTP_STATE_WRITABLE = 2,
    P2PP_UTP_STATE_EOF = 3,
    P2PP_UTP_STATE_DESTROYING = 4,
};

enum {
    P2PP_UTP_ERR_CONNREFUSED = 0,
    P2PP_UTP_ERR_CONNRESET = 1,
    P2PP_UTP_ERR_TIMEDOUT = 2,
};

typedef struct p2pp_utp_callbacks {
    void *userdata;
    int (*sendto)(void *userdata, const struct sockaddr *addr,
                  socklen_t addrlen, const uint8_t *buf, size_t len);
    void (*on_accept)(void *userdata, p2pp_utp_conn_t *conn);
    void (*on_connect)(void *userdata, p2pp_utp_conn_t *conn);
    void (*on_read)(void *userdata, p2pp_utp_conn_t *conn,
                    const uint8_t *data, size_t len);
    void (*on_state)(void *userdata, p2pp_utp_conn_t *conn, int state);
    void (*on_error)(void *userdata, p2pp_utp_conn_t *conn, int error_code);
    size_t (*read_buffer_size)(void *userdata, p2pp_utp_conn_t *conn);
} p2pp_utp_callbacks_t;

p2pp_utp_ctx_t *p2pp_utp_create(const p2pp_utp_callbacks_t *callbacks);
void p2pp_utp_destroy(p2pp_utp_ctx_t *ctx);
int p2pp_utp_set_target_delay(p2pp_utp_ctx_t *ctx, int microseconds);
int p2pp_utp_set_buffers(p2pp_utp_ctx_t *ctx, int sndbuf, int rcvbuf);

int p2pp_utp_process_udp(p2pp_utp_ctx_t *ctx,
                         const uint8_t *buf, size_t len,
                         const struct sockaddr *from, socklen_t fromlen);
void p2pp_utp_check_timeouts(p2pp_utp_ctx_t *ctx);
void p2pp_utp_issue_deferred_acks(p2pp_utp_ctx_t *ctx);

p2pp_utp_conn_t *p2pp_utp_connect(p2pp_utp_ctx_t *ctx,
                                  const struct sockaddr *addr,
                                  socklen_t addrlen, void *userdata);
void p2pp_utp_conn_set_userdata(p2pp_utp_conn_t *conn, void *userdata);
void *p2pp_utp_conn_get_userdata(const p2pp_utp_conn_t *conn);
ssize_t p2pp_utp_write(p2pp_utp_conn_t *conn, const void *data, size_t len);
void p2pp_utp_read_drained(p2pp_utp_conn_t *conn);
void p2pp_utp_shutdown(p2pp_utp_conn_t *conn, int how);
void p2pp_utp_close(p2pp_utp_conn_t *conn);
int p2pp_utp_getpeername(p2pp_utp_conn_t *conn, struct sockaddr *addr,
                         socklen_t *addrlen);

#ifdef __cplusplus
}
#endif

#endif
