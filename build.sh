#!/usr/bin/env bash
#
# 交叉编译 Android ELF 可执行文件（不需要 gradle / APK / Java / Android Studio）
#
# 产物只有一个：nativetool —— 启动器，内置 mbedTLS，负责测速、自更新、拉本体并运行。
#
# 用法:
#   ./build.sh                       编译（默认 arm64-v8a）
#   ABIS="arm64-v8a" ./build.sh      指定 ABI
#   STATIC=1 ./build.sh              静态链接（不依赖设备 libc.so）
#   MANIFEST_URL=https://... ./build.sh   换更新源
#   FORCE=1 ./build.sh               重建 mbedTLS 静态库
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

OUT="${OUT:-build}"
API="${API:-21}"
ABIS="${ABIS:-arm64-v8a}"
STATIC="${STATIC:-0}"
MANIFEST_URL="${MANIFEST_URL:-https://github.com/kin9178/nativetool/releases/latest/download/latest.txt}"
DQ='"'

SRCS=(src/launcher.c src/ui.c src/util.c src/net.c src/manifest.c)

# ---------- 找 NDK ----------
find_ndk() {
    local cands=()
    [ -n "${ANDROID_NDK_HOME:-}" ] && cands+=("$ANDROID_NDK_HOME")
    [ -n "${ANDROID_NDK_ROOT:-}" ] && cands+=("$ANDROID_NDK_ROOT")
    [ -n "${ANDROID_NDK:-}" ] && cands+=("$ANDROID_NDK")
    cands+=(/d/Android/NDK "/d/Android/SDK/ndk/"* "$HOME/Android/Sdk/ndk/"* "$HOME/Library/Android/sdk/ndk/"*)

    local c
    for c in "${cands[@]}"; do
        [ -d "$c/toolchains/llvm" ] && { echo "$c"; return 0; }
    done
    return 1
}

NDK="$(find_ndk)" || {
    echo "错误: 找不到 NDK。设置 ANDROID_NDK_HOME，或安装到 \$SDK/ndk/<版本>。" >&2
    exit 1
}

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) HOST_TAG=windows-x86_64 ;;
    Darwin*)              HOST_TAG=darwin-x86_64 ;;
    *)                    HOST_TAG=linux-x86_64 ;;
esac

BIN="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin"
EXT=""
case "$HOST_TAG" in windows-*) EXT=".exe" ;; esac

CLANG="$BIN/clang$EXT"
AR="$BIN/llvm-ar$EXT"
STRIP="$BIN/llvm-strip$EXT"

[ -x "$CLANG" ] || { echo "错误: 找不到 $CLANG" >&2; exit 1; }

if [ ! -d third_party/mbedtls/library ]; then
    echo "错误: 缺少 third_party/mbedtls（TLS 依赖）。" >&2
    echo "  修复: tools/fetch-mbedtls.sh" >&2
    exit 1
fi

triple_for() {
    case "$1" in
        arm64-v8a)   echo "aarch64-linux-android$API" ;;
        armeabi-v7a) echo "armv7a-linux-androideabi$API" ;;
        x86_64)      echo "x86_64-linux-android$API" ;;
        x86)         echo "i686-linux-android$API" ;;
        riscv64)     echo "riscv64-linux-android$API" ;;
        *)           echo "" ;;
    esac
}

# mbedTLS 静态库，按 ABI 缓存
build_mbed() {
    local triple="$1" objdir="$2" jobs
    mkdir -p "$objdir"
    jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

    printf '%s\0' third_party/mbedtls/library/*.c |
        CLANG="$CLANG" TRIPLE="$triple" OBJDIR="$objdir" \
        xargs -0 -P "$jobs" -n 1 bash -c '
            f="$1"
            o="$OBJDIR/$(basename "${f%.c}").o"
            [ -s "$o" ] && exit 0
            "$CLANG" --target="$TRIPLE" -O2 -fPIE -ffunction-sections -fdata-sections \
                -Wno-deprecated-declarations \
                -Ithird_party/mbedtls/include -c "$f" -o "$o"
        ' _

    "$AR" rcs "$objdir/libmbedtls.a" "$objdir"/*.o
}

echo "NDK   : $NDK"
echo "clang : $($CLANG --version | head -n1)"
echo "清单  : $MANIFEST_URL"
echo "模式  : $([ "$STATIC" = 1 ] && echo '静态链接' || echo '动态链接 bionic')"
echo

mkdir -p "$OUT"

for ABI in $ABIS; do
    TRIPLE="$(triple_for "$ABI")"
    if [ -z "$TRIPLE" ]; then
        echo "跳过未知 ABI: $ABI" >&2
        continue
    fi

    DEST="$OUT/$ABI"
    mkdir -p "$DEST"
    OBJDIR="$OUT/obj/$ABI"
    if [ "${FORCE:-0}" = 1 ]; then rm -rf "$OBJDIR"; fi
    build_mbed "$TRIPLE" "$OBJDIR"

    COMMON=(-O2 -g0 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations
            -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2
            -Ithird_party/mbedtls/include
            "-DNT_MANIFEST_URL=${DQ}${MANIFEST_URL}${DQ}")

    if [ "$STATIC" = 1 ]; then
        FLAGS=("${COMMON[@]}" -static -no-pie)
        LINK=(-static -no-pie -Wl,--gc-sections)
    else
        FLAGS=("${COMMON[@]}" -fPIE)
        LINK=(-fPIE -pie -Wl,--gc-sections)
    fi

    printf '>> %-12s %s\n' "$ABI" "$TRIPLE"

    "$CLANG" --target="$TRIPLE" "${FLAGS[@]}" "${LINK[@]}" \
        -o "$DEST/nativetool" "${SRCS[@]}" "$OBJDIR/libmbedtls.a" -lm

    "$STRIP" --strip-all "$DEST/nativetool" 2>/dev/null || true

    SIZE=$(wc -c < "$DEST/nativetool" | tr -d ' ')
    echo "   -> $DEST/nativetool  (${SIZE} 字节)"
done

echo
echo "完成。"
