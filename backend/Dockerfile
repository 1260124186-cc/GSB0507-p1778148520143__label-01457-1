# 多平台基础镜像：支持 linux/amd64 与 linux/arm64（可用 docker pull --platform linux/arm64 验证）
FROM --platform=$BUILDPLATFORM alpine:3.19 AS builder

RUN apk add --no-cache \
    build-base \
    cmake \
    libssh-dev \
    libevent-dev \
    curl-dev \
    pkgconfig

WORKDIR /build
COPY CMakeLists.txt .
COPY include/ include/
COPY src/ src/

RUN mkdir -p build && cd build && \
    cmake .. -DCMAKE_BUILD_TYPE=Release && \
    cmake --build . --target ssh_http_proxy

# 运行阶段：跨平台镜像
FROM alpine:3.19

RUN apk add --no-cache \
    libssh \
    libevent \
    curl \
    openssh \
    busybox-extras

# 容器内启动 sshd 供代理连接（演示用）
RUN mkdir -p /root/.ssh && chmod 700 /root/.ssh && \
    ssh-keygen -t ed25519 -f /etc/ssh/proxy_key -N "" && \
    cat /etc/ssh/proxy_key.pub >> /root/.ssh/authorized_keys && chmod 600 /root/.ssh/authorized_keys && \
    ssh-keygen -A && \
    sed -i 's/AllowTcpForwarding no/AllowTcpForwarding yes/' /etc/ssh/sshd_config && \
    echo "PermitRootLogin yes" >> /etc/ssh/sshd_config

COPY --from=builder /build/build/ssh_http_proxy /usr/local/bin/
COPY docker-entrypoint.sh /docker-entrypoint.sh
RUN chmod +x /docker-entrypoint.sh

EXPOSE 8080 9080

ENTRYPOINT ["/docker-entrypoint.sh"]
