/*
 * SSH HTTP 代理
 * - libevent: 事件循环，监听本地代理端口 8080（及隧道端口 9080）
 * - libssh: 客户端 socket 与 SSH 隧道 channel 绑定，数据异步双向转发
 * - libcurl: 处理 HTTP 请求，将请求转发到目标 SSH 服务器（经隧道）
 */
#include "proxy_server.h"
#include "logger.h"
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    /* 初始化日志系统 */
    const char *log_level_env = getenv("LOG_LEVEL");
    log_level_t log_level = LOG_LEVEL_INFO;
    if (log_level_env) {
        if (strcmp(log_level_env, "DEBUG") == 0) log_level = LOG_LEVEL_DEBUG;
        else if (strcmp(log_level_env, "WARN") == 0) log_level = LOG_LEVEL_WARN;
        else if (strcmp(log_level_env, "ERROR") == 0) log_level = LOG_LEVEL_ERROR;
    }
    logger_init(log_level, stderr);

    const char *listen_addr = "0.0.0.0";
    int listen_port = 8080;
    int tunnel_port = 9080;
    const char *ssh_host = getenv("SSH_HOST") ? getenv("SSH_HOST") : "127.0.0.1";
    int ssh_port = 22;
    const char *ssh_user = getenv("SSH_USER") ? getenv("SSH_USER") : "root";
    const char *ssh_key_path = getenv("SSH_KEY_PATH") ? getenv("SSH_KEY_PATH") : "";
    const char *remote_http_host = getenv("REMOTE_HTTP_HOST") ? getenv("REMOTE_HTTP_HOST") : "127.0.0.1";
    int remote_http_port = 80;
    const char *p;
    if ((p = getenv("SSH_PORT")) != NULL) ssh_port = atoi(p);
    if ((p = getenv("REMOTE_HTTP_PORT")) != NULL) remote_http_port = atoi(p);

    if (argc >= 2) ssh_host = argv[1];
    if (argc >= 3) ssh_user = argv[2];
    if (argc >= 4) ssh_key_path = argv[3];
    if (argc >= 5) remote_http_host = argv[4];
    if (argc >= 6) remote_http_port = atoi(argv[5]);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        LOG_FATAL("curl_global_init failed");
        return 1;
    }

    LOG_INFO("Starting SSH HTTP Proxy");
    LOG_INFO("Listen: %s:%d (HTTP proxy), tunnel port: %d", listen_addr, listen_port, tunnel_port);
    LOG_INFO("SSH target: %s@%s:%d -> HTTP %s:%d", ssh_user, ssh_host, ssh_port, remote_http_host, remote_http_port);

    int ret = proxy_server_run(listen_addr, listen_port, tunnel_port,
                               ssh_host, ssh_port, ssh_user, ssh_key_path[0] ? ssh_key_path : NULL,
                               remote_http_host, remote_http_port);
    if (ret != 0) {
        LOG_ERROR("proxy_server_run failed");
        curl_global_cleanup();
        return 1;
    }
    curl_global_cleanup();
    LOG_INFO("SSH HTTP Proxy stopped");
    return 0;
}
