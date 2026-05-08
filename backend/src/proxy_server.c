/*
 * libevent：创建事件循环，监听本地代理端口 8080，接受连接并转发
 * libcurl：用于处理 HTTP 请求，将请求转发到目标 SSH 服务器
 */
#include "proxy_server.h"
#include "ssh_tunnel.h"
#include "logger.h"
#include <libssh/libssh.h>
#include <curl/curl.h>
#include <event2/event.h>
#include <event2/listener.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

typedef struct {
    struct event_base *base;
    ssh_session session;
    const char *remote_http_host;
    int remote_http_port;
    int tunnel_port;
    struct event *ev_session;
    pthread_mutex_t session_mutex;
} proxy_ctx_t;

/* 隧道线程参数 */
typedef struct {
    ssh_session session;
    pthread_mutex_t *session_mutex;
    int client_fd;
    const char *remote_host;
    int remote_port;
} tunnel_thread_args_t;

/* HTTP 请求线程参数 */
typedef struct {
    ssh_session session;
    pthread_mutex_t *session_mutex;
    int client_fd;
    const char *remote_host;
    int remote_port;
    char request[8192];
    size_t request_len;
} http_thread_args_t;

/* libcurl socket 与 SSH channel 桥接上下文 */
typedef struct {
    ssh_channel channel;
    ssh_session session;
    pthread_mutex_t *session_mutex;
    int sv[2];  /* socketpair: sv[0]=libcurl用, sv[1]=我们用 */
    pthread_t bridge_tid;
    int running;
} curl_ssh_bridge_t;

static void on_session_readable(evutil_socket_t fd, short what, void *arg);

static void on_session_readable(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    proxy_ctx_t *px = (proxy_ctx_t *)arg;
    pthread_mutex_lock(&px->session_mutex);
    ssh_service_request(px->session, "ssh-connection");
    pthread_mutex_unlock(&px->session_mutex);
}

static ssize_t write_all(int fd, const void *buf, size_t count)
{
    size_t total = 0;
    while (total < count) {
        ssize_t n = write(fd, (const char *)buf + total, count - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return (ssize_t)total;
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static ssize_t send_all(int fd, const void *buf, size_t count, int flags)
{
    size_t total = 0;
    while (total < count) {
        ssize_t n = send(fd, (const char *)buf + total, count - total, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return (ssize_t)total;
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static int ssh_channel_write_all(ssh_channel channel, const void *buf, uint32_t count, pthread_mutex_t *mutex)
{
    uint32_t total = 0;
    while (total < count) {
        pthread_mutex_lock(mutex);
        int n = ssh_channel_write(channel, (const char *)buf + total, count - total);
        pthread_mutex_unlock(mutex);
        if (n < 0) {
            if (n == SSH_AGAIN) {
                usleep(1000);
                continue;
            }
            return -1;
        }
        if (n == 0) return 0;
        total += (uint32_t)n;
    }
    return (int)total;
}

/* 桥接线程：将 socketpair 的一端与 SSH channel 双向转发 */
static void *bridge_thread_func(void *arg)
{
    curl_ssh_bridge_t *bridge = (curl_ssh_bridge_t *)arg;
    int our_fd = bridge->sv[1];
    char buf[16384];
    int empty_count = 0;

    while (bridge->running) {
        struct pollfd pfd;
        pfd.fd = our_fd;
        pfd.events = POLLIN;
        int ret = poll(&pfd, 1, 50);

        int channel_has_data = 0;
        int channel_eof = 0;

        /* 从 socketpair 读取（libcurl 发送的数据）并写入 SSH channel */
        if (ret > 0 && (pfd.revents & POLLIN)) {
            ssize_t n = read(our_fd, buf, sizeof(buf));
            if (n <= 0) break;
            if (ssh_channel_write_all(bridge->channel, buf, (uint32_t)n, bridge->session_mutex) < 0) {
                break;
            }
        }

        /* 从 SSH channel 读取并写入 socketpair（供 libcurl 接收） */
        pthread_mutex_lock(bridge->session_mutex);
        int n = ssh_channel_read_nonblocking(bridge->channel, buf, sizeof(buf), 0);
        int is_eof = ssh_channel_is_eof(bridge->channel);
        pthread_mutex_unlock(bridge->session_mutex);

        if (n > 0) {
            channel_has_data = 1;
            empty_count = 0;
            if (write_all(our_fd, buf, (size_t)n) < 0) {
                break;
            }
        } else if (is_eof) {
            channel_eof = 1;
            break;
        } else {
            if (!channel_has_data) {
                empty_count++;
                if (empty_count > 200) {
                    pthread_mutex_lock(bridge->session_mutex);
                    int eof_check = ssh_channel_is_eof(bridge->channel);
                    pthread_mutex_unlock(bridge->session_mutex);
                    if (eof_check) break;
                    empty_count = 100;
                }
            }
        }
    }

    /* 退出前确保读取 SSH channel 中剩余的数据 - 更健壮的清理逻辑 */
    int consecutive_empty = 0;
    for (int i = 0; i < 500 && consecutive_empty < 100; i++) {
        pthread_mutex_lock(bridge->session_mutex);
        int n = ssh_channel_read_nonblocking(bridge->channel, buf, sizeof(buf), 0);
        int is_eof = ssh_channel_is_eof(bridge->channel);
        pthread_mutex_unlock(bridge->session_mutex);

        if (n > 0) {
            consecutive_empty = 0;
            if (write_all(our_fd, buf, (size_t)n) < 0) {
                break;
            }
        } else if (is_eof) {
            break;
        } else {
            consecutive_empty++;
            usleep(2000);
        }
    }

    return NULL;
}

/* libcurl 自定义 open socket 回调：返回我们的 socketpair fd */
static curl_socket_t curl_open_socket_cb(void *clientp,
                                         curlsocktype purpose,
                                         struct curl_sockaddr *address)
{
    (void)purpose;
    (void)address;
    curl_ssh_bridge_t *bridge = (curl_ssh_bridge_t *)clientp;
    return bridge->sv[0];
}

/* libcurl sockopt 回调：socket 已由我们创建，标记成功 */
static int curl_sockopt_cb(void *clientp, curl_socket_t curlfd, curlsocktype purpose)
{
    (void)clientp;
    (void)curlfd;
    (void)purpose;
    return CURL_SOCKOPT_ALREADY_CONNECTED;
}

/* libcurl 写回调：接收响应数据 */
struct response_data {
    char *data;
    size_t size;
};

static size_t curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    struct response_data *resp = (struct response_data *)userdata;
    size_t total = size * nmemb;
    char *new_data = realloc(resp->data, resp->size + total + 1);
    if (!new_data) return 0;
    resp->data = new_data;
    memcpy(resp->data + resp->size, ptr, total);
    resp->size += total;
    resp->data[resp->size] = '\0';
    return total;
}

/* 隧道线程：在独立线程中处理 SSH channel 与 client 的双向转发 */
static void *tunnel_thread_func(void *arg)
{
    tunnel_thread_args_t *args = (tunnel_thread_args_t *)arg;
    int client_fd = args->client_fd;

    pthread_mutex_lock(args->session_mutex);
    ssh_channel channel = ssh_channel_new(args->session);
    if (!channel) {
        pthread_mutex_unlock(args->session_mutex);
        close(client_fd);
        free(args);
        return NULL;
    }
    int rc = ssh_channel_open_forward(channel, args->remote_host, args->remote_port, "127.0.0.1", 0);
    pthread_mutex_unlock(args->session_mutex);

    if (rc != SSH_OK) {
        pthread_mutex_lock(args->session_mutex);
        ssh_channel_free(channel);
        pthread_mutex_unlock(args->session_mutex);
        close(client_fd);
        free(args);
        return NULL;
    }

    /* 双向转发循环 */
    char buf[16384];
    struct pollfd pfd;
    pfd.fd = client_fd;
    pfd.events = POLLIN;

    while (1) {
        int ret = poll(&pfd, 1, 50);

        /* 从 client 读取并写入 channel */
        if (ret > 0 && (pfd.revents & POLLIN)) {
            ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (ssh_channel_write_all(channel, buf, (uint32_t)n, args->session_mutex) < 0) {
                break;
            }
        }

        /* 从 channel 读取并写入 client */
        pthread_mutex_lock(args->session_mutex);
        int n = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 0);
        int is_eof = ssh_channel_is_eof(channel);
        pthread_mutex_unlock(args->session_mutex);

        if (n > 0) {
            if (send_all(client_fd, buf, (size_t)n, 0) < 0) {
                break;
            }
        } else if (is_eof) {
            break;
        }
    }

    /* 退出前确保读取 SSH channel 中剩余的数据 */
    int consecutive_empty = 0;
    for (int i = 0; i < 500 && consecutive_empty < 100; i++) {
        pthread_mutex_lock(args->session_mutex);
        int n = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 0);
        int is_eof = ssh_channel_is_eof(channel);
        pthread_mutex_unlock(args->session_mutex);

        if (n > 0) {
            consecutive_empty = 0;
            if (send_all(client_fd, buf, (size_t)n, 0) < 0) {
                break;
            }
        } else if (is_eof) {
            break;
        } else {
            consecutive_empty++;
            usleep(2000);
        }
    }

    pthread_mutex_lock(args->session_mutex);
    ssh_channel_close(channel);
    ssh_channel_free(channel);
    pthread_mutex_unlock(args->session_mutex);
    close(client_fd);
    free(args);
    return NULL;
}

/*
 * HTTP 线程：使用 libcurl 处理 HTTP 请求
 * libcurl 通过 socketpair 连接到 SSH channel，实现通过 SSH 隧道转发 HTTP 请求
 */
static void *http_thread_func(void *arg)
{
    http_thread_args_t *args = (http_thread_args_t *)arg;
    int client_fd = args->client_fd;

    /* 解析请求路径 */
    const char *path = strchr(args->request, ' ');
    char path_buf[1024] = "/";
    if (path) {
        path++;
        const char *path_end = strchr(path, ' ');
        if (path_end) {
            size_t pl = (size_t)(path_end - path);
            if (pl >= sizeof(path_buf)) pl = sizeof(path_buf) - 1;
            memcpy(path_buf, path, pl);
            path_buf[pl] = '\0';
        }
    }

    /* 打开 SSH channel 到目标 HTTP 服务（libssh direct-tcpip） */
    pthread_mutex_lock(args->session_mutex);
    ssh_channel channel = ssh_channel_new(args->session);
    if (!channel) {
        pthread_mutex_unlock(args->session_mutex);
        LOG_ERROR("Failed to create SSH channel for HTTP request");
        const char *err_resp = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
        close(client_fd);
        free(args);
        return NULL;
    }
    int rc = ssh_channel_open_forward(channel, args->remote_host, args->remote_port, "127.0.0.1", 0);
    pthread_mutex_unlock(args->session_mutex);

    if (rc != SSH_OK) {
        pthread_mutex_lock(args->session_mutex);
        ssh_channel_free(channel);
        pthread_mutex_unlock(args->session_mutex);
        LOG_ERROR("SSH channel open forward failed to %s:%d", args->remote_host, args->remote_port);
        const char *err_resp = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
        close(client_fd);
        free(args);
        return NULL;
    }
    LOG_DEBUG("SSH channel opened to %s:%d for path %s", args->remote_host, args->remote_port, path_buf);

    /* 创建 socketpair 用于 libcurl 与 SSH channel 之间的桥接 */
    curl_ssh_bridge_t bridge;
    bridge.channel = channel;
    bridge.session = args->session;
    bridge.session_mutex = args->session_mutex;
    bridge.running = 1;

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, bridge.sv) != 0) {
        pthread_mutex_lock(args->session_mutex);
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        pthread_mutex_unlock(args->session_mutex);
        const char *err_resp = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
        close(client_fd);
        free(args);
        return NULL;
    }

    /* 启动桥接线程：socketpair <-> SSH channel */
    if (pthread_create(&bridge.bridge_tid, NULL, bridge_thread_func, &bridge) != 0) {
        close(bridge.sv[0]);
        close(bridge.sv[1]);
        pthread_mutex_lock(args->session_mutex);
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        pthread_mutex_unlock(args->session_mutex);
        const char *err_resp = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
        close(client_fd);
        free(args);
        return NULL;
    }

    /*
     * 使用 libcurl 发起 HTTP 请求
     * libcurl 将通过 socketpair 发送请求，桥接线程将其转发到 SSH channel
     */
    CURL *curl = curl_easy_init();
    if (!curl) {
        bridge.running = 0;
        pthread_join(bridge.bridge_tid, NULL);
        close(bridge.sv[0]);
        close(bridge.sv[1]);
        pthread_mutex_lock(args->session_mutex);
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        pthread_mutex_unlock(args->session_mutex);
        const char *err_resp = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
        close(client_fd);
        free(args);
        return NULL;
    }

    char url[2048];
    snprintf(url, sizeof(url), "http://%s:%d%s", args->remote_host, args->remote_port, path_buf);

    struct response_data resp_data = {NULL, 0};

    /* 配置 libcurl 使用我们的 socketpair */
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, curl_open_socket_cb);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, &bridge);
    curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, curl_sockopt_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp_data);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    /* libcurl 执行 HTTP 请求：请求通过 socketpair -> 桥接线程 -> SSH channel 发送 */
    LOG_DEBUG("libcurl performing HTTP request to %s", url);
    CURLcode res = curl_easy_perform(curl);

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    /* 停止桥接线程 */
    bridge.running = 0;
    shutdown(bridge.sv[1], SHUT_RDWR);
    pthread_join(bridge.bridge_tid, NULL);

    /* 发送响应给客户端 */
    if (res == CURLE_OK && resp_data.data && resp_data.size > 0) {
        LOG_INFO("HTTP request completed: %s -> %ld, %zu bytes", path_buf, http_code, resp_data.size);
        char header[256];
        int header_len = snprintf(header, sizeof(header),
            "HTTP/1.1 %ld OK\r\n"
            "Content-Length: %zu\r\n"
            "Content-Type: text/html\r\n"
            "X-Proxy: SSH-Tunnel-libcurl\r\n"
            "Connection: close\r\n\r\n",
            http_code ? http_code : 200, resp_data.size);
        send_all(client_fd, header, (size_t)header_len, 0);
        send_all(client_fd, resp_data.data, resp_data.size, 0);
    } else {
        LOG_WARN("HTTP request failed: %s, curl error: %s", path_buf, curl_easy_strerror(res));
        const char *err_resp = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        send_all(client_fd, err_resp, strlen(err_resp), 0);
    }

    if (resp_data.data) free(resp_data.data);
    curl_easy_cleanup(curl);
    close(bridge.sv[0]);
    close(bridge.sv[1]);

    pthread_mutex_lock(args->session_mutex);
    ssh_channel_close(channel);
    ssh_channel_free(channel);
    pthread_mutex_unlock(args->session_mutex);

    close(client_fd);
    free(args);
    return NULL;
}

static void on_tunnel_accept(struct evconnlistener *listener, evutil_socket_t fd,
                             struct sockaddr *a, int socklen, void *arg);
static void on_http_accept(struct evconnlistener *listener, evutil_socket_t fd,
                           struct sockaddr *a, int socklen, void *arg);

/* 9080 端口：接受连接后启动线程处理 SSH 隧道转发 */
static void on_tunnel_accept(struct evconnlistener *listener, evutil_socket_t fd,
                             struct sockaddr *a, int socklen, void *arg)
{
    (void)listener;
    (void)a;
    (void)socklen;
    proxy_ctx_t *px = (proxy_ctx_t *)arg;

    tunnel_thread_args_t *args = malloc(sizeof(*args));
    if (!args) {
        close(fd);
        return;
    }
    args->session = px->session;
    args->session_mutex = &px->session_mutex;
    args->client_fd = fd;
    args->remote_host = px->remote_http_host;
    args->remote_port = px->remote_http_port;

    pthread_t tid;
    if (pthread_create(&tid, NULL, tunnel_thread_func, args) != 0) {
        free(args);
        close(fd);
        return;
    }
    pthread_detach(tid);
}

/* 8080 端口：接受连接后启动线程，使用 libcurl 处理 HTTP 请求 */
static void on_http_accept(struct evconnlistener *listener, evutil_socket_t fd,
                           struct sockaddr *a, int socklen, void *arg)
{
    (void)listener;
    (void)a;
    (void)socklen;
    proxy_ctx_t *px = (proxy_ctx_t *)arg;

    http_thread_args_t *args = malloc(sizeof(*args));
    if (!args) {
        LOG_ERROR("Failed to allocate memory for HTTP request");
        close(fd);
        return;
    }
    args->session = px->session;
    args->session_mutex = &px->session_mutex;
    args->client_fd = fd;
    args->remote_host = px->remote_http_host;
    args->remote_port = px->remote_http_port;

    /* 设置 socket 为非阻塞模式读取请求头 */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    /* 读取客户端 HTTP 请求，使用 poll 等待数据 */
    size_t total = 0;
    int timeout_ms = 5000;  /* 5 秒超时 */
    while (total < sizeof(args->request) - 1) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int ret = poll(&pfd, 1, timeout_ms);
        if (ret <= 0) {
            LOG_WARN("HTTP request read timeout or error");
            break;
        }
        ssize_t n = recv(fd, args->request + total, sizeof(args->request) - 1 - total, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            break;
        }
        total += (size_t)n;
        if (total >= 4 &&
            args->request[total - 1] == '\n' && args->request[total - 2] == '\r' &&
            args->request[total - 3] == '\n' && args->request[total - 4] == '\r')
            break;
    }
    args->request[total] = '\0';
    args->request_len = total;

    /* 恢复阻塞模式 */
    fcntl(fd, F_SETFL, flags);

    if (total == 0) {
        LOG_WARN("Empty HTTP request received");
        free(args);
        close(fd);
        return;
    }
    LOG_DEBUG("Received HTTP request: %zu bytes", total);

    pthread_t tid;
    if (pthread_create(&tid, NULL, http_thread_func, args) != 0) {
        free(args);
        close(fd);
        return;
    }
    pthread_detach(tid);
}

int proxy_server_listen(struct event_base *base, const char *listen_addr, int listen_port, int tunnel_port,
                       const char *ssh_host, int ssh_port, const char *ssh_user, const char *ssh_key_path,
                       const char *remote_http_host, int remote_http_port)
{
    proxy_ctx_t *px = calloc(1, sizeof(*px));
    if (!px) return -1;
    px->base = base;
    px->remote_http_host = remote_http_host;
    px->remote_http_port = remote_http_port;
    px->tunnel_port = tunnel_port;
    pthread_mutex_init(&px->session_mutex, NULL);

    LOG_INFO("Connecting to SSH server %s:%d as %s", ssh_host, ssh_port, ssh_user);
    ssh_session session = ssh_tunnel_connect(ssh_host, ssh_port, ssh_user, ssh_key_path ? ssh_key_path : "");
    if (!session) {
        LOG_ERROR("Failed to connect to SSH server");
        pthread_mutex_destroy(&px->session_mutex);
        free(px);
        return -1;
    }
    px->session = session;

    int fd = ssh_tunnel_get_fd(session);
    px->ev_session = event_new(base, fd, EV_READ | EV_PERSIST, on_session_readable, px);
    if (!px->ev_session) {
        ssh_disconnect(session);
        ssh_free(session);
        pthread_mutex_destroy(&px->session_mutex);
        free(px);
        return -1;
    }
    event_add(px->ev_session, NULL);

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)listen_port);
    if (listen_addr && inet_pton(AF_INET, listen_addr, &sin.sin_addr) != 1)
        sin.sin_addr.s_addr = htonl(INADDR_ANY);
    struct evconnlistener *listener_http = evconnlistener_new_bind(
        base, on_http_accept, px,
        LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE,
        -1, (struct sockaddr *)&sin, sizeof(sin)
    );
    if (!listener_http) {
        LOG_ERROR("Failed to bind HTTP listener on port %d", listen_port);
        event_free(px->ev_session);
        ssh_disconnect(session);
        ssh_free(session);
        pthread_mutex_destroy(&px->session_mutex);
        free(px);
        return -1;
    }
    LOG_INFO("HTTP proxy listening on %s:%d", listen_addr, listen_port);

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)tunnel_port);
    sin.sin_addr.s_addr = htonl(INADDR_ANY);
    struct evconnlistener *listener_tunnel = evconnlistener_new_bind(
        base, on_tunnel_accept, px,
        LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE,
        -1, (struct sockaddr *)&sin, sizeof(sin)
    );
    if (!listener_tunnel) {
        LOG_ERROR("Failed to bind tunnel listener on port %d", tunnel_port);
        evconnlistener_free(listener_http);
        event_free(px->ev_session);
        ssh_disconnect(session);
        ssh_free(session);
        pthread_mutex_destroy(&px->session_mutex);
        free(px);
        return -1;
    }
    LOG_INFO("Tunnel port listening on %d", tunnel_port);
    LOG_INFO("Proxy server initialized successfully");
    (void)listener_http;
    (void)listener_tunnel;
    return 0;
}

int proxy_server_run(const char *listen_addr, int listen_port, int tunnel_port,
                     const char *ssh_host, int ssh_port, const char *ssh_user, const char *ssh_key_path,
                     const char *remote_http_host, int remote_http_port)
{
    struct event_base *base = event_base_new();
    if (!base) return -1;
    int ret = proxy_server_listen(base, listen_addr, listen_port, tunnel_port,
                                 ssh_host, ssh_port, ssh_user, ssh_key_path,
                                 remote_http_host, remote_http_port);
    if (ret != 0) {
        event_base_free(base);
        return ret;
    }
    event_base_dispatch(base);
    event_base_free(base);
    return 0;
}
