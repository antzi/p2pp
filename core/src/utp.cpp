#include "p2pp/utp.h"

#include "utp.h"

#include <set>
#include <cstdlib>

struct p2pp_utp_conn {
    p2pp_utp_ctx_t *ctx = nullptr;
    utp_socket *sock = nullptr;
    void *userdata = nullptr;
    int closed = 0;
};

struct p2pp_utp_ctx {
    utp_context *utp = nullptr;
    p2pp_utp_callbacks_t cb{};
    std::set<p2pp_utp_conn *> conns;
    bool destroying = false;
};

static p2pp_utp_ctx_t *ctx_from_utp(utp_callback_arguments *a)
{
    return static_cast<p2pp_utp_ctx_t *>(
        utp_context_get_userdata(a->context));
}

static p2pp_utp_conn_t *conn_from_socket(utp_socket *s)
{
    return s ? static_cast<p2pp_utp_conn_t *>(utp_get_userdata(s)) : nullptr;
}

static uint64 utp_cb_sendto(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (ctx && ctx->cb.sendto && a->buf && a->address) {
        ctx->cb.sendto(ctx->cb.userdata, a->address, a->address_len,
                       reinterpret_cast<const uint8_t *>(a->buf), a->len);
    }
    return 0;
}

static uint64 utp_cb_on_accept(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = new p2pp_utp_conn();
    conn->ctx = ctx;
    conn->sock = a->socket;
    utp_set_userdata(a->socket, conn);
    ctx->conns.insert(conn);
    if (!ctx->destroying && ctx->cb.on_accept)
        ctx->cb.on_accept(ctx->cb.userdata, conn);
    return 0;
}

static uint64 utp_cb_on_connect(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = conn_from_socket(a->socket);
    if (conn && !ctx->destroying && ctx->cb.on_connect)
        ctx->cb.on_connect(ctx->cb.userdata, conn);
    return 0;
}

static uint64 utp_cb_on_read(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = conn_from_socket(a->socket);
    if (conn && !ctx->destroying && ctx->cb.on_read) {
        ctx->cb.on_read(ctx->cb.userdata, conn,
                        reinterpret_cast<const uint8_t *>(a->buf), a->len);
    }
    return 0;
}

static uint64 utp_cb_on_error(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = conn_from_socket(a->socket);
    if (conn && !ctx->destroying && ctx->cb.on_error)
        ctx->cb.on_error(ctx->cb.userdata, conn, a->error_code);
    return 0;
}

static uint64 utp_cb_on_state(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = conn_from_socket(a->socket);
    if (!conn)
        return 0;
    int state = 0;
    switch (a->state) {
    case UTP_STATE_CONNECT:
        state = P2PP_UTP_STATE_CONNECT;
        break;
    case UTP_STATE_WRITABLE:
        state = P2PP_UTP_STATE_WRITABLE;
        break;
    case UTP_STATE_EOF:
        state = P2PP_UTP_STATE_EOF;
        break;
    case UTP_STATE_DESTROYING:
        state = P2PP_UTP_STATE_DESTROYING;
        break;
    default:
        break;
    }
    if (state == P2PP_UTP_STATE_DESTROYING) {
        if (!ctx->destroying && ctx->cb.on_state)
            ctx->cb.on_state(ctx->cb.userdata, conn, state);
        ctx->conns.erase(conn);
        utp_set_userdata(a->socket, nullptr);
        delete conn;
        return 0;
    }
    if (!ctx->destroying && state != 0 && ctx->cb.on_state)
        ctx->cb.on_state(ctx->cb.userdata, conn, state);
    return 0;
}

static uint64 utp_cb_read_buffer_size(utp_callback_arguments *a)
{
    p2pp_utp_ctx_t *ctx = ctx_from_utp(a);
    if (!ctx || !a->socket)
        return 0;
    p2pp_utp_conn_t *conn = conn_from_socket(a->socket);
    if (conn && !ctx->destroying && ctx->cb.read_buffer_size) {
        return (uint64)ctx->cb.read_buffer_size(ctx->cb.userdata, conn);
    }
    return 0;
}

extern "C" {

p2pp_utp_ctx_t *p2pp_utp_create(const p2pp_utp_callbacks_t *callbacks)
{
    p2pp_utp_ctx_t *ctx = new p2pp_utp_ctx();
    ctx->utp = utp_init(2);
    if (!ctx->utp) {
        delete ctx;
        return nullptr;
    }
    if (callbacks)
        ctx->cb = *callbacks;
    utp_context_set_userdata(ctx->utp, ctx);
    utp_set_callback(ctx->utp, UTP_SENDTO, &utp_cb_sendto);
    utp_set_callback(ctx->utp, UTP_ON_ACCEPT, &utp_cb_on_accept);
    utp_set_callback(ctx->utp, UTP_ON_CONNECT, &utp_cb_on_connect);
    utp_set_callback(ctx->utp, UTP_ON_READ, &utp_cb_on_read);
    utp_set_callback(ctx->utp, UTP_ON_ERROR, &utp_cb_on_error);
    utp_set_callback(ctx->utp, UTP_ON_STATE_CHANGE, &utp_cb_on_state);
    utp_set_callback(ctx->utp, UTP_GET_READ_BUFFER_SIZE,
                     &utp_cb_read_buffer_size);
    return ctx;
}

void p2pp_utp_destroy(p2pp_utp_ctx_t *ctx)
{
    if (!ctx)
        return;
    ctx->destroying = true;
    if (ctx->utp) {
        utp_destroy(ctx->utp);
        ctx->utp = nullptr;
    }
    for (p2pp_utp_conn_t *conn : ctx->conns)
        delete conn;
    ctx->conns.clear();
    delete ctx;
}

int p2pp_utp_set_target_delay(p2pp_utp_ctx_t *ctx, int microseconds)
{
    if (!ctx || !ctx->utp || microseconds <= 0)
        return -1;
    return utp_context_set_option(ctx->utp, UTP_TARGET_DELAY, microseconds);
}

int p2pp_utp_set_buffers(p2pp_utp_ctx_t *ctx, int sndbuf, int rcvbuf)
{
    if (!ctx || !ctx->utp || sndbuf <= 0 || rcvbuf <= 0)
        return -1;
    if (utp_context_set_option(ctx->utp, UTP_SNDBUF, sndbuf) != 0)
        return -1;
    return utp_context_set_option(ctx->utp, UTP_RCVBUF, rcvbuf);
}

int p2pp_utp_process_udp(p2pp_utp_ctx_t *ctx,
                         const uint8_t *buf, size_t len,
                         const struct sockaddr *from, socklen_t fromlen)
{
    if (!ctx || !ctx->utp || !buf || !from || fromlen == 0)
        return 0;
    return utp_process_udp(
        ctx->utp, reinterpret_cast<const byte *>(buf), len, from, fromlen);
}

void p2pp_utp_check_timeouts(p2pp_utp_ctx_t *ctx)
{
    if (ctx && ctx->utp)
        utp_check_timeouts(ctx->utp);
}

void p2pp_utp_issue_deferred_acks(p2pp_utp_ctx_t *ctx)
{
    if (ctx && ctx->utp)
        utp_issue_deferred_acks(ctx->utp);
}

p2pp_utp_conn_t *p2pp_utp_connect(p2pp_utp_ctx_t *ctx,
                                  const struct sockaddr *addr,
                                  socklen_t addrlen, void *userdata)
{
    if (!ctx || !ctx->utp || !addr || addrlen == 0)
        return nullptr;
    if (addr->sa_family != AF_INET && addr->sa_family != AF_INET6)
        return nullptr;
    utp_socket *sock = utp_create_socket(ctx->utp);
    if (!sock)
        return nullptr;
    p2pp_utp_conn_t *conn = new p2pp_utp_conn();
    conn->ctx = ctx;
    conn->sock = sock;
    conn->userdata = userdata;
    utp_set_userdata(sock, conn);
    ctx->conns.insert(conn);
    if (utp_connect(sock, addr, addrlen) != 0) {
        ctx->conns.erase(conn);
        utp_set_userdata(sock, nullptr);
        delete conn;
        return nullptr;
    }
    return conn;
}

void p2pp_utp_conn_set_userdata(p2pp_utp_conn_t *conn, void *userdata)
{
    if (conn)
        conn->userdata = userdata;
}

void *p2pp_utp_conn_get_userdata(const p2pp_utp_conn_t *conn)
{
    return conn ? conn->userdata : nullptr;
}

ssize_t p2pp_utp_write(p2pp_utp_conn_t *conn, const void *data, size_t len)
{
    if (!conn || !conn->sock || conn->closed || !data || len == 0)
        return 0;
    return utp_write(conn->sock, const_cast<void *>(data), len);
}

void p2pp_utp_read_drained(p2pp_utp_conn_t *conn)
{
    if (conn && conn->sock && !conn->closed)
        utp_read_drained(conn->sock);
}

void p2pp_utp_shutdown(p2pp_utp_conn_t *conn, int how)
{
    if (conn && conn->sock && !conn->closed)
        utp_shutdown(conn->sock, how);
}

void p2pp_utp_close(p2pp_utp_conn_t *conn)
{
    if (!conn || !conn->sock || conn->closed)
        return;
    conn->closed = 1;
    utp_close(conn->sock);
}

int p2pp_utp_getpeername(p2pp_utp_conn_t *conn, struct sockaddr *addr,
                         socklen_t *addrlen)
{
    if (!conn || !conn->sock || !addr || !addrlen)
        return -1;
    return utp_getpeername(conn->sock, addr, addrlen);
}

} // extern "C"
