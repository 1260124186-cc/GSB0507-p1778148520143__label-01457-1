#ifndef PROXY_SERVER_H
#define PROXY_SERVER_H

struct event_base;

/* 创建事件循环，监听本地代理端口 8080（HTTP）与隧道端口 9080（socket<->SSH 绑定），
 * 8080 上使用 libcurl 将请求转发到 127.0.0.1:tunnel_port（即 9080），9080 通过 libssh 转发到目标 */
int proxy_server_run(const char *listen_addr, int listen_port, int tunnel_port,
                     const char *ssh_host, int ssh_port, const char *ssh_user, const char *ssh_key_path,
                     const char *remote_http_host, int remote_http_port);

/* 在已有 base 上添加 8080 与隧道端口监听 */
int proxy_server_listen(struct event_base *base, const char *listen_addr, int listen_port, int tunnel_port,
                       const char *ssh_host, int ssh_port, const char *ssh_user, const char *ssh_key_path,
                       const char *remote_http_host, int remote_http_port);

#endif /* PROXY_SERVER_H */
