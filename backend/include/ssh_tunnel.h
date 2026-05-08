#ifndef SSH_TUNNEL_H
#define SSH_TUNNEL_H

#include <stddef.h>
#include <stdint.h>

struct event_base;
struct ssh_session_struct;
typedef struct ssh_session_struct *ssh_session;

/* SSH 隧道上下文：将客户端 socket 与 SSH channel 绑定，异步双向转发 */
typedef struct ssh_tunnel_ctx ssh_tunnel_ctx;

/* 创建 SSH 会话并连接到服务器（非阻塞需在事件循环中轮询） */
ssh_session ssh_tunnel_connect(const char *host, int port, const char *user, const char *key_path);

/* 获取会话对应的 fd，用于加入 libevent */
int ssh_tunnel_get_fd(ssh_session session);

/* 在会话上处理待处理的 SSH 报文（可读时调用） */
int ssh_tunnel_service_request(ssh_session session);

/* 为指定客户端 fd 打开 direct-tcpip 通道并绑定，返回隧道上下文，失败返回 NULL */
ssh_tunnel_ctx *ssh_tunnel_bind_channel(ssh_session session, int client_fd,
                                        const char *remote_host, int remote_port,
                                        struct event_base *base);

/* 从事件循环中移除并关闭隧道，释放上下文 */
void ssh_tunnel_unbind(ssh_tunnel_ctx *ctx);

/* 内部转发：从 channel 读数据写向 client，从 client 读数据写向 channel（由 libevent 回调） */
void ssh_tunnel_on_session_readable(ssh_session session, struct event_base *base);
void ssh_tunnel_on_client_readable(ssh_tunnel_ctx *ctx);

/* 从 channel 读到 to_client 缓冲并尝试写入 client（session 可读时对每个 ctx 调用） */
void ssh_tunnel_pump_channel_to_client(ssh_tunnel_ctx *ctx);
int ssh_tunnel_channel_is_eof(ssh_tunnel_ctx *ctx);
int ssh_tunnel_is_closed(ssh_tunnel_ctx *ctx);

#endif /* SSH_TUNNEL_H */
