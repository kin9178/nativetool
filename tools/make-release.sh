#!/usr/bin/env bash
#
# 打一个 GitHub Release 用的发布包：一个 ELF + 一份清单。
#
# 用法:
#   GH_REPO=yourname/yourrepo ./tools/make-release.sh
#   GH_REPO=yourname/yourrepo TAG=v5.0.0 ABIS="arm64-v8a" ./tools/make-release.sh
#
# 产出 dist/:
#   nativetool-arm64-v8a   ELF（自己检查/下载/替换自己）
#   latest.txt             清单（名字固定，URL 永久指向最新）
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

ABIS="$ABIS" ./build.sh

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
    SRC="build/$ABI/nativetool"
    [ -f "$SRC" ] || { echo "缺少 $SRC" >&2; exit 1; }

    NAME="nativetool-$ABI"
    cp "$SRC" "dist/$NAME"
    SUM="$(sha_of "dist/$NAME")"

    {
        echo "version=$VERSION"
        echo "$ABI.url=$BASE/$NAME"
        echo "$ABI.sha256=$SUM"
    } >> "$MANIFEST"

    printf '  %-12s %7s B  %s\n' "$ABI" "$(wc -c < "$SRC" | tr -d ' ')" "$SUM"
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
echo "  ./nativetool          # 公告 → 测速选节点 → 检查更新 → 菜单"
echo "  ./nativetool update   # 只检查/更新，不启动"
echo "  ./nativetool version  # 看版本"
