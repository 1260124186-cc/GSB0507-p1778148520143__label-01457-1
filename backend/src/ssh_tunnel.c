/*
 * libssh：将客户端 socket 与 SSH 隧道 channel 绑定，实现数据异步双向转发
 */
#include "ssh_tunnel.h"
#include "logger.h"
#include <libssh/libssh.h>
#include <event2/event.h>
#include <event2/bufferevent.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>

#define BUF_SIZE 16384

struct ssh_tunnel_ctx {
    ssh_session session;
    ssh_channel channel;
    int client_fd;
    struct event_base *base;
    struct event *ev_client_read;
    struct event *ev_client_write;
    char *to_channel_buf;
    size_t to_channel_len;
    size_t to_channel_sent;
    char *to_client_buf;
    size_t to_client_len;
    size_t to_client_sent;
    int closed;
};

static void try_write_to_channel(ssh_tunnel_ctx *ctx);
static void try_write_to_client(ssh_tunnel_ctx *ctx);
static void on_client_read(evutil_socket_t fd, short what, void *arg);
static void on_client_write(evutil_socket_t fd, short what, void *arg);
static void close_tunnel(ssh_tunnel_ctx *ctx);

ssh_session ssh_tunnel_connect(const char *host, int port, const char *user, const char *key_path)
{
    ssh_session session = ssh_new();
    if (!session) return NULL;

    ssh_options_set(session, SSH_OPTIONS_HOST, host);
    ssh_options_set(session, SSH_OPTIONS_PORT, &port);
    ssh_options_set(session, SSH_OPTIONS_USER, user);
    if (key_path && key_path[0])
        ssh_options_set(session, SSH_OPTIONS_IDENTITY, key_path);

    /* 禁用严格主机密钥检查（容器内演示用） */
    int strict = 0;
    ssh_options_set(session, SSH_OPTIONS_STRICTHOSTKEYCHECK, &strict);

    int rc = ssh_connect(session);
    if (rc != SSH_OK) {
        LOG_ERROR("ssh_connect failed: %s", ssh_get_error(session));
        ssh_free(session);
        return NULL;
    }

    /* 自动接受主机密钥 */
    ssh_session_update_known_hosts(session);

    rc = ssh_userauth_publickey_auto(session, NULL, NULL);
    if (rc != SSH_AUTH_SUCCESS) {
        LOG_ERROR("ssh_userauth failed: %s", ssh_get_error(session));
        ssh_disconnect(session);
        ssh_free(session);
        return NULL;
    }
    LOG_INFO("SSH connection established to %s:%d as %s", host, port, user);
    return session;
}

int ssh_tunnel_get_fd(ssh_session session)
{
    return ssh_get_fd(session);
}

int ssh_tunnel_service_request(ssh_session session)
{
    return ssh_service_request(session, "ssh-connection");
}

static void try_write_to_channel(ssh_tunnel_ctx *ctx)
{
    if (ctx->closed || ctx->to_channel_len == 0) return;
    if (!ctx->channel) return;

    size_t remain = ctx->to_channel_len - ctx->to_channel_sent;
    int n = ssh_channel_write(ctx->channel, ctx->to_channel_buf + ctx->to_channel_sent, (uint32_t)remain);
    if (n > 0) {
        ctx->to_channel_sent += (size_t)n;
        if (ctx->to_channel_sent >= ctx->to_channel_len) {
            ctx->to_channel_len = 0;
            ctx->to_channel_sent = 0;
            event_del(ctx->ev_client_write);
        }
        return;
    }
    if (n == SSH_AGAIN) return;
    close_tunnel(ctx);
}

static void try_write_to_client(ssh_tunnel_ctx *ctx)
{
    if (ctx->closed || ctx->to_client_len == 0) return;

    ssize_t n = send(ctx->client_fd, ctx->to_client_buf + ctx->to_client_sent,
                     ctx->to_client_len - ctx->to_client_sent, 0);
    if (n > 0) {
        ctx->to_client_sent += (size_t)n;
        if (ctx->to_client_sent >= ctx->to_client_len) {
            ctx->to_client_len = 0;
            ctx->to_client_sent = 0;
        }
        return;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
    close_tunnel(ctx);
}

static void on_client_read(evutil_socket_t fd, short what, void *arg)
{
    ssh_tunnel_ctx *ctx = (ssh_tunnel_ctx *)arg;
    if (ctx->closed) return;

    char buf[BUF_SIZE];
    ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) {
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            close_tunnel(ctx);
        return;
    }

    if (!ctx->channel) return;
    int w = ssh_channel_write(ctx->channel, buf, (uint32_t)n);
    if (w < 0 && w != SSH_AGAIN) {
        close_tunnel(ctx);
        return;
    }
    if (w >= 0 && (size_t)w < (size_t)n) {
        size_t rest = (size_t)n - (size_t)w;
        if (ctx->to_channel_len + rest > BUF_SIZE * 4) { close_tunnel(ctx); return; }
        if (!ctx->to_channel_buf) ctx->to_channel_buf = malloc(BUF_SIZE * 4);
        memcpy(ctx->to_channel_buf + ctx->to_channel_len, buf + w, rest);
        ctx->to_channel_len += rest;
        if (!ctx->ev_client_write)
            ctx->ev_client_write = event_new(ctx->base, fd, EV_WRITE, on_client_write, ctx);
        event_add(ctx->ev_client_write, NULL);
    }
}

static void on_client_write(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    try_write_to_channel((ssh_tunnel_ctx *)arg);
}

void ssh_tunnel_on_client_readable(ssh_tunnel_ctx *ctx)
{
    on_client_read((evutil_socket_t)ctx->client_fd, EV_READ, ctx);
}

void ssh_tunnel_on_session_readable(ssh_session session, struct event_base *base)
{
    if (ssh_service_request(session, "ssh-connection") != SSH_OK) return;
    (void)base;
}

static void close_tunnel(ssh_tunnel_ctx *ctx)
{
    if (ctx->closed) return;
    ctx->closed = 1;
    if (ctx->ev_client_read) { event_del(ctx->ev_client_read); event_free(ctx->ev_client_read); ctx->ev_client_read = NULL; }
    if (ctx->ev_client_write) { event_del(ctx->ev_client_write); event_free(ctx->ev_client_write); ctx->ev_client_write = NULL; }
    if (ctx->channel) { ssh_channel_close(ctx->channel); ssh_channel_free(ctx->channel); ctx->channel = NULL; }
    if (ctx->client_fd >= 0) { close(ctx->client_fd); ctx->client_fd = -1; }
    free(ctx->to_channel_buf);
    free(ctx->to_client_buf);
}

ssh_tunnel_ctx *ssh_tunnel_bind_channel(ssh_session session, int client_fd,
                                        const char *remote_host, int remote_port,
                                        struct event_base *base)
{
    ssh_channel channel = ssh_channel_new(session);
    if (!channel) return NULL;

    int rc = ssh_channel_open_forward(channel, remote_host, (uint32_t)remote_port, "127.0.0.1", 0);
    if (rc != SSH_OK) {
        ssh_channel_free(channel);
        return NULL;
    }

    ssh_tunnel_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        return NULL;
    }
    ctx->session = session;
    ctx->channel = channel;
    ctx->client_fd = client_fd;
    ctx->base = base;
    ctx->ev_client_read = event_new(base, client_fd, EV_READ | EV_PERSIST, on_client_read, ctx);
    if (!ctx->ev_client_read) {
        close_tunnel(ctx);
        free(ctx);
        return NULL;
    }
    event_add(ctx->ev_client_read, NULL);
    return ctx;
}

void ssh_tunnel_unbind(ssh_tunnel_ctx *ctx)
{
    close_tunnel(ctx);
    free(ctx);
}

void ssh_tunnel_pump_channel_to_client(ssh_tunnel_ctx *ctx)
{
    if (ctx->closed || !ctx->channel) return;
    if (ctx->to_client_len >= BUF_SIZE * 4) return;

    char buf[BUF_SIZE];
    int n = ssh_channel_read_nonblocking(ctx->channel, buf, sizeof(buf), 0);
    if (n <= 0) return;
    if (!ctx->to_client_buf) ctx->to_client_buf = malloc(BUF_SIZE * 4);
    size_t off = ctx->to_client_len;
    if (off + (size_t)n > BUF_SIZE * 4) n = (int)(BUF_SIZE * 4 - off);
    memcpy(ctx->to_client_buf + off, buf, (size_t)n);
    ctx->to_client_len += (size_t)n;
    try_write_to_client(ctx);
}

int ssh_tunnel_channel_is_eof(ssh_tunnel_ctx *ctx)
{
    return ctx->closed || (ctx->channel && ssh_channel_is_eof(ctx->channel));
}

int ssh_tunnel_is_closed(ssh_tunnel_ctx *ctx)
{
    return ctx ? ctx->closed : 1;
}
