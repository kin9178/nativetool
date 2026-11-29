#!/usr/bin/env bash
# 下载 mbedTLS 到 third_party/mbedtls（更新功能需要它）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

VER="${MBEDTLS_VERSION:-3.6.2}"
DEST="third_party/mbedtls"

if [ -d "$DEST/library" ]; then
    echo "已存在: $DEST"
    exit 0
fi

mkdir -p third_party
TMP="third_party/.mbedtls-$VER.tar.gz"

echo "下载 mbedTLS $VER ..."
curl -fsSL -o "$TMP" "https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/mbedtls-$VER.tar.gz"
tar xzf "$TMP" -C third_party
mv "third_party/mbedtls-mbedtls-$VER" "$DEST"
rm -f "$TMP"

echo "完成: $DEST"
