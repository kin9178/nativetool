#!/system/bin/sh
#
# 设备端更新脚本（不依赖内置 TLS，用系统的 curl / wget）
#
# 适用: Termux（有 curl）、Magisk 环境（有 busybox wget）、部分带 wget 的 ROM。
# 用法:
#   NATIVETOOL_MANIFEST=https://.../latest.txt sh update.sh
#   ABI=arm64-v8a NATIVETOOL_MANIFEST=... sh update.sh --check
#
# 如果设备上既没有 curl 也没有 wget，用 ELF 自带的 `nativetool update`。
set -eu

PROG=${PROG:-nativetool}
DIR=${DIR:-$(cd "$(dirname "$0")" && pwd)}
MANIFEST=${NATIVETOOL_MANIFEST:-}
CHECK=0
[ "${1:-}" = "--check" ] && CHECK=1

if [ -z "$MANIFEST" ]; then
    echo "缺少清单地址: NATIVETOOL_MANIFEST=https://... sh $0" >&2
    exit 2
fi

# ---- 选下载器 ----
if command -v curl >/dev/null 2>&1; then
    fetch() { curl -fsSL "$1"; }
elif command -v wget >/dev/null 2>&1; then
    fetch() { wget -q -O - "$1"; }
else
    echo "没有 curl / wget，改用: $DIR/$PROG update" >&2
    exit 2
fi

# ---- ABI ----
if [ -z "${ABI:-}" ]; then
    ABI=$(getprop ro.product.cpu.abi 2>/dev/null || echo arm64-v8a)
fi

TMPD=$(mktemp -d 2>/dev/null || echo /data/local/tmp)
TMP_M="$TMPD/nt-manifest.$$"
trap 'rm -f "$TMP_M" "$TMPD/nt-new.$$"' EXIT

echo ">> 清单 $MANIFEST"
fetch "$MANIFEST" > "$TMP_M"

LATEST=$(sed -n 's/^version=//p' "$TMP_M" | head -n1 | tr -d '\r')
[ -n "$LATEST" ] || { echo "清单里没有 version=" >&2; exit 1; }

CUR=$("$DIR/$PROG" version 2>/dev/null | awk '{print $2}')
echo "   当前 $CUR / 最新 $LATEST"

[ "$CUR" = "$LATEST" ] && [ $CHECK = 0 ] && { echo "已是最新。"; exit 0; }
[ $CHECK = 1 ] && { echo "可更新到 $LATEST。"; exit 0; }

URL=$(sed -n "s/^$ABI\.url=//p" "$TMP_M" | head -n1 | tr -d '\r')
SHA=$(sed -n "s/^$ABI\.sha256=//p" "$TMP_M" | head -n1 | tr -d '\r')
[ -n "$URL" ] || { echo "清单里没有 $ABI.url" >&2; exit 1; }

echo ">> 下载 $URL"
fetch "$URL" > "$TMPD/nt-new.$$"

if [ -n "$SHA" ]; then
    if command -v sha256sum >/dev/null 2>&1; then
        GOT=$(sha256sum "$TMPD/nt-new.$$" | awk '{print $1}')
    else
        GOT=$(busybox sha256sum "$TMPD/nt-new.$$" | awk '{print $1}')
    fi
    [ "$GOT" = "$SHA" ] || { echo "SHA-256 不匹配: $GOT != $SHA" >&2; exit 1; }
fi

chmod 755 "$TMPD/nt-new.$$"
mv -f "$TMPD/nt-new.$$" "$DIR/$PROG"
echo "已更新到 $LATEST"
