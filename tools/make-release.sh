#!/usr/bin/env bash
#
# 打一个 GitHub Release 用的发布包：引导器 + 本体（明文和密文）+ 清单。
#
# 用法:
#   GH_REPO=you/repo ./tools/make-release.sh
#   GH_REPO=you/repo TAG=v5.4.0 ABIS="arm64-v8a" ./tools/make-release.sh
#
# 产出 dist/:
#   nativetool-arm64-v8a               引导器（更新自己 + 取本体）
#   nativetool-payload-arm64-v8a       本体明文（备用，引导器会跳过解密）
#   nativetool-payload-arm64-v8a.enc   本体密文（引导器默认用这个）
#   latest.txt                         清单（固定名字，URL 永久指向最新）
#   notice.txt                         公告（有就带）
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
VERSION="$(sed -n 's/^#define NT_VERSION "\(.*\)"/\1/p' src/version.h | head -n1)"
TAG="${TAG:-v$VERSION}"

[ -n "$VERSION" ] || { echo "读不到 src/version.h 里的 NT_VERSION" >&2; exit 1; }

echo "版本: $VERSION"
echo "仓库: $REPO    tag: $TAG"

ABIS="$ABIS" TARGET=both ./build.sh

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

encrypt() {
    local src="$1" dst="$2"
    if command -v node >/dev/null 2>&1; then
        node tools/encrypt.js "$src" "$dst"
    elif command -v openssl >/dev/null 2>&1; then
        local iv
        iv="$(openssl rand -hex 16)"
        { printf '%s' "$iv" | xxd -r -p
          openssl enc -aes-256-cbc -K 9f3c1d7a5b2e8640c1a9d4f6b8e2031757ac6e8d2f4091b3c7d5a6e8f1029384 \
                  -iv "$iv" -nosalt -in "$src" ; } > "$dst"
        echo "  $src -> $dst  $(wc -c < "$src" | tr -d ' ') B -> $(wc -c < "$dst" | tr -d ' ') B"
    else
        echo "缺少 node / openssl，无法加密本体" >&2; exit 1
    fi
}

BASE="https://github.com/$REPO/releases/latest/download"
MANIFEST="dist/latest.txt"
: > "$MANIFEST"

FIRST=1
for ABI in $ABIS; do
    L_SRC="build/$ABI/nativetool"
    P_SRC="build/$ABI/nativetool-payload"
    [ -f "$L_SRC" ] || { echo "缺少 $L_SRC" >&2; exit 1; }
    [ -f "$P_SRC" ] || { echo "缺少 $P_SRC" >&2; exit 1; }

    L_NAME="nativetool-$ABI"
    P_NAME="nativetool-payload-$ABI"
    E_NAME="nativetool-payload-$ABI.enc"

    cp "$L_SRC" "dist/$L_NAME"
    cp "$P_SRC" "dist/$P_NAME"
    encrypt "dist/$P_NAME" "dist/$E_NAME"

    L_SUM="$(sha_of "dist/$L_NAME")"
    P_SUM="$(sha_of "dist/$P_NAME")"
    E_SUM="$(sha_of "dist/$E_NAME")"

    {
        if [ "$FIRST" = 1 ]; then
            echo "version=$VERSION"
            FIRST=0
        fi
        echo "$ABI.url=$BASE/$L_NAME"
        echo "$ABI.sha256=$L_SUM"
        echo "payload.version=$VERSION"
        echo "payload.$ABI.url=$BASE/$P_NAME"
        echo "payload.$ABI.sha256=$P_SUM"
        echo "payload.$ABI.enc.url=$BASE/$E_NAME"
        echo "payload.$ABI.enc.sha256=$E_SUM"
    } >> "$MANIFEST"

    printf '  %-12s 引导器 %7s B  %s\n' "$ABI" "$(wc -c < "$L_SRC" | tr -d ' ')" "$L_SUM"
    printf '  %-12s 本体   %7s B  %s\n' "$ABI" "$(wc -c < "$P_SRC" | tr -d ' ')" "$P_SUM"
    printf '  %-12s 密文   %7s B  %s\n' "$ABI" "$(wc -c < "dist/$E_NAME" | tr -d ' ')" "$E_SUM"
done

if [ -f notice.txt ]; then
    cp notice.txt dist/notice.txt
    echo "公告 dist/notice.txt   $(wc -c < notice.txt | tr -d ' ') B"
fi

echo
echo "清单 dist/latest.txt:"
sed 's/^/  /' "$MANIFEST"
echo
echo "下一步 —— 上传（二选一）:"
echo "  gh release create $TAG dist/* --title \"$VERSION\" --notes \"release $VERSION\""
echo "  或者网页 https://github.com/$REPO/releases/new 手动上传 dist/ 下所有文件"
echo
echo "设备端:"
echo "  ./nativetool          # 公告 → 选节点 → 自更新 → 取本体并运行（本体只在内存里）"
echo "  ./nativetool update   # 只更新引导器"
echo "  ./nativetool version  # 看版本"
