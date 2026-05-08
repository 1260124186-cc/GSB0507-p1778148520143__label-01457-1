#!/bin/sh
# 自测脚本：需先在项目根目录执行 docker compose up -d
set -e

# 切换到项目根目录
cd "$(dirname "$0")/.."

echo "=== 检查容器 ==="
if ! docker compose ps 2>/dev/null | grep -q "Up"; then
  echo "请先执行: docker compose up -d"
  exit 1
fi
echo "容器运行中"

echo "=== 测 8080 代理 ==="
result=$(curl -s --max-time 30 http://localhost:8080/ 2>/dev/null || echo "")
if echo "$result" | grep -q "SSH Proxy OK"; then
  echo "OK 8080"
else
  echo "FAIL 8080"
  echo "返回内容: $result"
  exit 1
fi

echo "=== 自测通过 ==="
