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
# 本体版本可以单独给（比如换成一个不跟着 nativetool 版本走的程序）
[ -f payload.version ] && PAYLOAD_VERSION="$(sed -n '1p' payload.version | tr -d '\r')"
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

# 本体用哪个文件：PAYLOAD_SRC > payload/paradise-loader > 从固定地址下载
PAYLOAD_SRC="${PAYLOAD_SRC:-}"
if [ -z "$PAYLOAD_SRC" ]; then
    if [ -f payload/paradise-loader ]; then
        PAYLOAD_SRC=payload/paradise-loader
    else
        mkdir -p build/cache
        PAYLOAD_SRC=build/cache/paradise-loader
        if [ ! -f "$PAYLOAD_SRC" ]; then
            echo "下载本体 paradise-loader ..."
            curl -fL --retry 3 --max-time 300 -o "$PAYLOAD_SRC" \
                "https://github.com/$REPO/releases/download/tools/paradise-loader" \
                || { echo "拉不到 paradise-loader，可用 PAYLOAD_SRC=路径 指定本地文件" >&2; exit 1; }
        fi
    fi
fi
echo "本体文件: $PAYLOAD_SRC  $(wc -c < "$PAYLOAD_SRC" | tr -d ' ') B"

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
    P_SRC="$PAYLOAD_SRC"
    [ -f "$L_SRC" ] || { echo "缺少 $L_SRC" >&2; exit 1; }
    [ -f "$P_SRC" ] || { echo "缺少 $P_SRC" >&2; exit 1; }

    L_NAME="nativetool-launcher-$ABI"
    P_NAME="paradise-loader"
    cp "$L_SRC" "dist/$L_NAME"
    cp "$P_SRC" "dist/$P_NAME"
    L_SUM="$(sha_of "dist/$L_NAME")"
    P_SUM="$(sha_of "dist/$P_NAME")"

    # 单文件包：本体 + 版本 + 校验 + 公告 + 节点 全在一个文件里
    B_NAME="nativetool-bundle-$ABI"
    if [ "${WITH_BUNDLE:-0}" != "1" ]; then
        B_SUM=""
    elif command -v node >/dev/null 2>&1; then
        node tools/build-bundle.js "dist/$P_NAME" "dist/$B_NAME" \
            "$PAYLOAD_VERSION" "$LAUNCHER_VERSION" "$MIN_VERSION" \
            "$( [ -f notice.txt ] && echo notice.txt || echo /dev/null )" ""
    else
        echo "缺少 node，没法打包单文件" >&2; exit 1
    fi
    if [ "${WITH_BUNDLE:-0}" = "1" ]; then B_SUM="$(sha_of "dist/$B_NAME")"; fi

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
        echo "launcher.version=$LAUNCHER_VERSION"
        echo "launcher.$ABI.url=$BASE/$L_NAME"
        echo "launcher.$ABI.sha256=$L_SUM"
        if [ -n "$B_SUM" ]; then
            echo "bundle.version=$PAYLOAD_VERSION"
            echo "bundle.$ABI.url=$BASE/$B_NAME"
            echo "bundle.$ABI.sha256=$B_SUM"
        fi
        echo "min.version=$MIN_VERSION"
    } >> "$MANIFEST"

    printf '  %-12s 引导器 %7s B  %s\n' "$ABI" "$(wc -c < "$L_SRC" | tr -d ' ')" "$L_SUM"
    printf '  %-12s 本体   %7s B  %s\n' "$ABI" "$(wc -c < "$P_SRC" | tr -d ' ')" "$P_SUM"
    if [ -n "$B_SUM" ]; then
        printf '  %-12s 包     %7s B  %s\n' "$ABI" "$(wc -c < "dist/$B_NAME" | tr -d ' ')" "$B_SUM"
    fi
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
