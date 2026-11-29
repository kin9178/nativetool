#!/usr/bin/env bash
#
# 把一个版本的附件和清单打进 dist/，然后交给 gh release create 上传。
#
#   GH_REPO=kin9178/nativetool TAG=v7.0.0 ./tools/make-release.sh
#
# 产物:
#   dist/nativetool-launcher-arm64-v8a   启动器
#   dist/paradise-loader                 本体（外部二进制，只验 sha 不改内容）
#   dist/notice.txt                      免责声明
#   dist/latest.txt                      清单（设备拉这个）
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

REPO="${GH_REPO:-kin9178/nativetool}"
ABI="${ABI:-arm64-v8a}"
PAYLOAD_BASE="https://github.com/${REPO}/releases/download/tools/paradise-loader"

VERSION="$(grep -oP 'NT_VERSION "\K[0-9.]+' src/version.h)"
LAUNCHER_VERSION="$(grep -oP 'NT_LAUNCHER_VERSION "\K[0-9.]+' src/version.h)"
PAYLOAD_FILE="${PAYLOAD_SRC:-payload/paradise-loader}"

echo "版本    : $VERSION（启动器 $LAUNCHER_VERSION）"
echo "仓库    : $REPO"
echo "ABI     : $ABI"

# ---------- 启动器 ----------
if [ ! -f "build/$ABI/nativetool" ] || [ "${REBUILD:-1}" = 1 ]; then
    ABIS="$ABI" ./build.sh
fi

# ---------- 本体 ----------
if [ ! -f "$PAYLOAD_FILE" ]; then
    mkdir -p payload
    echo "本地没有本体，下载一份…"
    curl -fsSL --retry 2 -o "$PAYLOAD_FILE" "$PAYLOAD_BASE"
fi

# ---------- 打包 ----------
rm -rf dist
mkdir -p dist

cp "build/$ABI/nativetool" "dist/nativetool-launcher-$ABI"
cp "$PAYLOAD_FILE" "dist/paradise-loader"
cp notice.txt "dist/notice.txt"
chmod 0755 "dist/nativetool-launcher-$ABI" "dist/paradise-loader"

sha() { sha256sum "$1" | cut -d' ' -f1; }

S_LAUNCHER="$(sha "dist/nativetool-launcher-$ABI")"
S_PAYLOAD="$(sha "dist/paradise-loader")"

BASE="https://github.com/$REPO/releases/latest/download"

cat > dist/latest.txt <<EOF
version=$VERSION
url.$ABI=$BASE/paradise-loader
sha256.$ABI=$S_PAYLOAD
launcher.version=$LAUNCHER_VERSION
launcher.url.$ABI=$BASE/nativetool-launcher-$ABI
launcher.sha256.$ABI=$S_LAUNCHER
notice.url=$BASE/notice.txt

# ↓ 兼容 6.x 及更早的启动器（它们读 bundle.*/launcher.<abi>.*），
#   老版本会先把自己换成 4.0.0，之后再用上面的新字段。
payload.version=$VERSION
bundle.$ABI.url=$BASE/paradise-loader
bundle.$ABI.sha256=$S_PAYLOAD
payload.$ABI.url=$BASE/paradise-loader
payload.$ABI.sha256=$S_PAYLOAD
launcher.$ABI.url=$BASE/nativetool-launcher-$ABI
launcher.$ABI.sha256=$S_LAUNCHER
EOF

echo
echo "== dist =="
ls -l dist | tail -n +2
echo
echo "== latest.txt =="
cat dist/latest.txt
