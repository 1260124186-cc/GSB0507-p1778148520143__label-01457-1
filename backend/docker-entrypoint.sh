#!/bin/sh
set -e
# 后台启动 sshd，代理连接本机 22 端口
/usr/sbin/sshd
# 简单 HTTP 服务在 80 端口，供代理转发验证
mkdir -p /var/www && echo '<!DOCTYPE html><html><body><h1>SSH Proxy OK</h1></body></html>' > /var/www/index.html
httpd -f -p 80 -h /var/www &
exec /usr/local/bin/ssh_http_proxy \
    127.0.0.1 \
    root \
    /etc/ssh/proxy_key \
    127.0.0.1 \
    80
