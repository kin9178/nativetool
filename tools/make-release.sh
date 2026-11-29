#!/usr/bin/env bash
#
# 打一个 GitHub Release 用的发布包：二进制 + 清单。
#
# 用法:
#   GH_REPO=yourname/yourrepo ./tools/make-release.sh
#   GH_REPO=yourname/yourrepo TAG=v1.2.0 ABIS="arm64-v8a" ./tools/make-release.sh
#
# 产出 dist/:
#   nativetool-arm64-v8a        二进制（上传到 Release）
#   nativetool-armeabi-v7a
#   nativetool-x86_64
#   latest.txt                  清单（也上传到 Release，名字固定为 latest.txt）
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

REPO="${GH_REPO:-}"
if [ -z "$REPO" ]; then
    echo "用法: GH_REPO=owner/repo $0" >&2
    exit 2
fi

NAME="${NAME:-nativetool}"
ABIS="${ABIS:-arm64-v8a armeabi-v7a x86_64}"
VERSION="$(sed -n 's/^#define NT_VERSION "\(.*\)"/\1/p' src/version.h | head -n1)"
TAG="${TAG:-v$VERSION}"

[ -n "$VERSION" ] || { echo "读不到 src/version.h 里的 NT_VERSION" >&2; exit 1; }

echo "版本: $VERSION  仓库: $REPO  tag: $TAG"

ABIS="$ABIS" WITH_UPDATE=1 ./build.sh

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

MANIFEST="dist/latest.txt"
echo "version=$VERSION" > "$MANIFEST"

for ABI in $ABIS; do
    SRC="build/$ABI/$NAME"
    [ -f "$SRC" ] || { echo "缺少 $SRC" >&2; exit 1; }
    cp "$SRC" "dist/$NAME-$ABI"
    SUM="$(sha_of "dist/$NAME-$ABI")"
    {
        echo "$ABI.url=https://github.com/$REPO/releases/latest/download/$NAME-$ABI"
        echo "$ABI.sha256=$SUM"
    } >> "$MANIFEST"
    printf '  %-12s %s  %s\n' "$ABI" "$SUM" "$(wc -c < "$SRC" | tr -d ' ')"
done

echo
echo "清单 dist/latest.txt:"
sed 's/^/  /' "$MANIFEST"
echo
echo "下一步 —— 上传（二选一）:"
echo "  gh release create $TAG dist/* --title \"$VERSION\" --notes \"release $VERSION\""
echo "  或者网页 https://github.com/$REPO/releases/new 手动上传 dist/ 下所有文件"
echo
echo "设备端更新:"
echo "  NATIVETOOL_MANIFEST=https://github.com/$REPO/releases/latest/download/latest.txt $NAME update"
