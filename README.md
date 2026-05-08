# SSH HTTP 代理

## How to Run

在项目根目录执行：

```bash
docker-compose up --build -d
```

代理地址：<http://localhost:8080>（HTTP 请求经 SSH 隧道转发到目标服务器）。

停止服务：

```bash
docker compose down
```

---

## Services

| 服务    | 目录        | 端口       | 说明 |
|---------|-------------|------------|------|
| backend | `backend/`  | 8080, 9080 | libssh + libevent + libcurl：事件循环监听 8080，通过 SSH 隧道转发 HTTP 请求到目标服务器 |

---

## 测试账号

本项目为 SSH 隧道代理，无登录账号。容器内为演示自建：

- SSH 服务：容器内 `127.0.0.1:22`（sshd），使用密钥 `/etc/ssh/proxy_key`
- 目标 HTTP：容器内 `127.0.0.1:80`（httpd，返回 `SSH Proxy OK`）

如需连接自有 SSH 服务器，可通过环境变量配置（`SSH_HOST`、`SSH_USER`、`SSH_KEY_PATH`、`REMOTE_HTTP_HOST`、`REMOTE_HTTP_PORT`）。

日志级别可通过环境变量 `LOG_LEVEL` 配置（可选值：`DEBUG`、`INFO`、`WARN`、`ERROR`，默认 `INFO`）。

---

## 题目内容

- libssh   将客户端 socket 与 SSH 隧道 socket 绑定，实现数据异步转发
- libevent 创建事件循环，监听本地代理端口8080
- libcurl  用于处理HTTP请求，将请求转发到目标SSH服务器

---

## 自测流程

### 1. 构建并启动

```bash
docker compose up --build -d
```

### 2. 确认容器运行

```bash
docker compose ps
```

**预期**：`backend` 状态为 `Up`，端口映射 `8080->8080`、`9080->9080`。

### 3. 测试代理

```bash
curl -s http://localhost:8080/
```

**预期**：返回 HTML，内含 `SSH Proxy OK`：

```html
<!DOCTYPE html><html><body><h1>SSH Proxy OK</h1></body></html>
```

### 4. 一键自测脚本

```bash
chmod +x backend/test.sh
./backend/test.sh
```

**预期**：输出 `OK 8080`、`自测通过`。

### 5. 停止

```bash
docker compose down
```

---

## 项目介绍

基于 **libssh**、**libevent**、**libcurl** 的 SSH HTTP 代理：在本地监听 8080，将 HTTP 请求经 SSH 隧道转发到目标服务器。

### 技术实现

- **libssh**：建立 SSH 会话，通过 `ssh_channel_open_forward` 创建 direct-tcpip 通道，将客户端请求转发到目标主机。
- **libevent**：事件循环，监听 8080 端口接受 HTTP 请求，9080 端口作为隧道入口。
- **libcurl**：通过 `curl_easy_perform()` 处理 HTTP 请求，使用自定义 socket 回调（`CURLOPT_OPENSOCKETFUNCTION`）将请求数据桥接到 SSH channel，实现 HTTP 请求通过 SSH 隧道转发。

### 核心流程

1. libevent 监听 8080 端口，接受客户端 HTTP 请求
2. 在独立线程中打开 libssh 的 SSH channel（direct-tcpip）
3. 通过 socketpair 桥接，libcurl 的 `curl_easy_perform()` 发起 HTTP 请求
4. 请求数据经 SSH channel 转发到目标服务器，响应原路返回

### 日志系统

统一的日志模块，支持：

- **日志级别**：DEBUG、INFO、WARN、ERROR、FATAL
- **时间戳**：精确到秒的时间记录
- **源码定位**：自动记录文件名和行号
- **彩色输出**：不同级别使用不同颜色
- **线程安全**：支持多线程环境

日志格式：`[时间] [级别] [文件:行号] 消息`

---

## 项目目录

```
.
├── .gitignore
├── README.md
├── docker-compose.yml
└── backend/
    ├── CMakeLists.txt
    ├── Dockerfile
    ├── Makefile
    ├── docker-entrypoint.sh
    ├── test.sh
    ├── include/
    │   ├── logger.h
    │   ├── proxy_server.h
    │   └── ssh_tunnel.h
    └── src/
        ├── logger.c
        ├── main.c
        ├── proxy_server.c
        └── ssh_tunnel.c
```
