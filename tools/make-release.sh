#!/usr/bin/env bash
#
# 打一个 GitHub Release 用的发布包：引导器 + 本体 + 清单。
#
# 用法:
#   GH_REPO=yourname/yourrepo ./tools/make-release.sh
#   GH_REPO=yourname/yourrepo TAG=v2.0.0 ABIS="arm64-v8a" ./tools/make-release.sh
#
# 产出 dist/:
#   nativetool-launcher-arm64-v8a   引导器（带 TLS，负责下载/校验/启动）
#   nativetool-payload-arm64-v8a    本体（十几 KB，真正的程序）
#   latest.txt                      清单（名字固定）
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

REPO="${GH_REPO:-}"
if [ -z "$REPO" ]; then
    echo "用法: GH_REPO=owner/repo $0" >&2
    exit 2
fi

ABIS="${ABIS:-arm64-v8a}"
PAYLOAD_VERSION="$(sed -n 's/^#define NT_VERSION "\(.*\)"/\1/p' src/version.h | head -n1)"
LAUNCHER_VERSION="$(sed -n 's/^#define NT_LAUNCHER_VERSION "\(.*\)"/\1/p' src/launcher.c | head -n1)"
TAG="${TAG:-v$PAYLOAD_VERSION}"
MIN_VERSION="$(sed -n 's/^min\.version=//p' policy.txt 2>/dev/null | head -n1)"
MIN_VERSION="${MIN_VERSION:-$PAYLOAD_VERSION}"

[ -n "$PAYLOAD_VERSION" ] || { echo "读不到 src/version.h 里的 NT_VERSION" >&2; exit 1; }
[ -n "$LAUNCHER_VERSION" ] || { echo "读不到 src/launcher.c 里的 NT_LAUNCHER_VERSION" >&2; exit 1; }

echo "本体  : $PAYLOAD_VERSION"
echo "引导器: $LAUNCHER_VERSION"
echo "仓库  : $REPO    tag: $TAG"

BOTH=1 ABIS="$ABIS" ./build.sh

rm -rf dist
mkdir -p dist

sha_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v python >/dev/null 2>&1; then
        python - "$1" <<'PY'
import hashlib, sys
print(hashlib.sha256(open(sys.argv[1], 'rb').read()).hexdigest())
PY
    else
        echo "缺少 sha256sum / python" >&2; exit 1
    fi
}

BASE="https://github.com/$REPO/releases/latest/download"
MANIFEST="dist/latest.txt"
: > "$MANIFEST"

for ABI in $ABIS; do
    L_SRC="build/$ABI/nativetool"
    P_SRC="build/$ABI/nativetool-payload"
    [ -f "$L_SRC" ] || { echo "缺少 $L_SRC" >&2; exit 1; }
    [ -f "$P_SRC" ] || { echo "缺少 $P_SRC" >&2; exit 1; }

    L_NAME="nativetool-launcher-$ABI"
    P_NAME="nativetool-payload-$ABI"
    cp "$L_SRC" "dist/$L_NAME"
    cp "$P_SRC" "dist/$P_NAME"
    L_SUM="$(sha_of "dist/$L_NAME")"
    P_SUM="$(sha_of "dist/$P_NAME")"

    # 给引导器用的密文本体
    P_ENC="dist/$P_NAME.enc"
    if command -v node >/dev/null 2>&1; then
        node tools/encrypt.js "dist/$P_NAME" "$P_ENC"
    elif command -v openssl >/dev/null 2>&1; then
        KEY_HEX=9f3c1d7a5b2e8640c1a9d4f6b8e2031757ac6e8d2f4091b3c7d5a6e8f1029384
        IV_HEX="$(openssl rand -hex 16)"
        openssl enc -aes-256-cbc -K "$KEY_HEX" -iv "$IV_HEX" -nosalt \
            -in "dist/$P_NAME" -out "dist/$P_NAME.ct"
        printf '%s' "$IV_HEX" | xxd -r -p > "dist/$P_NAME.iv"
        cat "dist/$P_NAME.iv" "dist/$P_NAME.ct" > "$P_ENC"
        rm -f "dist/$P_NAME.ct" "dist/$P_NAME.iv"
    else
        echo "缺少 node / openssl，没法加密本体" >&2; exit 1
    fi
    P_ENC_SUM="$(sha_of "$P_ENC")"

    # 单文件包：本体密文 + 版本 + 校验 + 公告 + 节点 全在一个文件里
    B_NAME="nativetool-bundle-$ABI"
    if command -v node >/dev/null 2>&1; then
        node tools/build-bundle.js "dist/$P_NAME" "dist/$B_NAME" \
            "$PAYLOAD_VERSION" "$LAUNCHER_VERSION" "$MIN_VERSION" \
            "$( [ -f notice.txt ] && echo notice.txt || echo /dev/null )" ""
    else
        echo "缺少 node，没法打包单文件" >&2; exit 1
    fi
    B_SUM="$(sha_of "dist/$B_NAME")"

    # 老版本（1.x 单文件）认下面这两行，让它能平滑升到引导器
    {
        echo "version=$PAYLOAD_VERSION"
        echo "$ABI.url=$BASE/$L_NAME"
        echo "$ABI.sha256=$L_SUM"
    } >> "$MANIFEST"

    {
        echo "payload.version=$PAYLOAD_VERSION"
        echo "payload.$ABI.url=$BASE/$P_NAME"
        echo "payload.$ABI.sha256=$P_SUM"
        echo "payload.$ABI.enc.url=$BASE/$P_NAME.enc"
        echo "payload.$ABI.enc.sha256=$P_ENC_SUM"
        echo "launcher.version=$LAUNCHER_VERSION"
        echo "launcher.$ABI.url=$BASE/$L_NAME"
        echo "launcher.$ABI.sha256=$L_SUM"
        echo "bundle.version=$PAYLOAD_VERSION"
        echo "bundle.$ABI.url=$BASE/$B_NAME"
        echo "bundle.$ABI.sha256=$B_SUM"
        echo "min.version=$MIN_VERSION"
    } >> "$MANIFEST"

    printf '  %-12s 引导器 %7s B  %s\n' "$ABI" "$(wc -c < "$L_SRC" | tr -d ' ')" "$L_SUM"
    printf '  %-12s 本体   %7s B  %s\n' "$ABI" "$(wc -c < "$P_SRC" | tr -d ' ')" "$P_SUM"
    printf '  %-12s 包     %7s B  %s\n' "$ABI" "$(wc -c < "dist/$B_NAME" | tr -d ' ')" "$B_SUM"
done

if [ -f policy.txt ]; then
    while IFS= read -r line; do
        case "$line" in
            ""|"#"*) continue ;;
            *=*) echo "$line" >> "$MANIFEST" ;;
        esac
    done < policy.txt
    echo "策略  已并入清单（$(grep -cvE '^\s*(#|$)' policy.txt) 行）"
fi

if [ -f notice.txt ]; then
    cp notice.txt dist/notice.txt
    echo "公告 dist/notice.txt  $(wc -c < notice.txt | tr -d ' ') B"
fi

echo
echo "清单 dist/latest.txt:"
sed 's/^/  /' "$MANIFEST"
echo
echo "下一步 —— 上传（二选一）:"
echo "  gh release create $TAG dist/* --title \"$PAYLOAD_VERSION\" --notes \"release $PAYLOAD_VERSION\""
echo "  或者网页 https://github.com/$REPO/releases/new 手动上传 dist/ 下所有文件"
echo
echo "设备端:"
echo "  nativetool            # 引导器：缺什么装什么，然后启动本体"
echo "  nativetool --update   # 只检查/更新，不启动"
echo "  nativetool --version  # 看引导器和本体各自版本"
