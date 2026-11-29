#!/usr/bin/env bash
#
# 用 Android NDK 的 clang 交叉编译出独立的 Android ELF 可执行文件。
# 不需要 gradle、不需要 APK、不需要 Java。
#
# 两个产物：
#   nativetool         引导器：带 TLS，负责下载/校验/替换并启动本体（~570KB）
#   nativetool-payload 程序本体：纯业务，不带 TLS/更新代码（~10KB）
#
# 用法:
#   ./build.sh                   只编引导器
#   TARGET=payload ./build.sh    只编本体
#   BOTH=1 ./build.sh            两个都编（发布时用这个）
#   WITH_UPDATE=0 ./build.sh     引导器不编 TLS（产物 ~10KB，只用于本机验证）
#   STATIC=1 ./build.sh          静态链接（单文件，不依赖设备 libc.so）
#   MANIFEST_URL=https://... ./build.sh    把清单地址编进引导器
#   ABIS="arm64-v8a" ./build.sh  API=24 ./build.sh  FORCE=1 ./build.sh
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

TARGET="${TARGET:-launcher}"
BOTH="${BOTH:-0}"
OUT="${OUT:-build}"
API="${API:-21}"
ABIS="${ABIS:-arm64-v8a}"
STATIC="${STATIC:-0}"
WITH_UPDATE="${WITH_UPDATE:-1}"
# 默认清单地址编进引导器：设备上直接跑就有更新源，不用设环境变量。
# 换仓库时改这里，或构建时 MANIFEST_URL=https://... ./build.sh 覆盖。
MANIFEST_URL="${MANIFEST_URL:-https://github.com/kin9178/nativetool/releases/latest/download/latest.txt}"
DQ='"'

if [ "$BOTH" = 1 ]; then
    BOTH=0 TARGET=launcher ./build.sh
    echo
    BOTH=0 TARGET=payload ./build.sh
    exit 0
fi

case "$TARGET" in
    launcher)
        DEFAULT_NAME=nativetool
        SRCS_BASE=(src/launcher.c)
        ;;
    payload)
        DEFAULT_NAME=nativetool-payload
        SRCS_BASE=(src/main.c)
        ;;
    *)
        echo "错误: TARGET 只能是 launcher 或 payload（现在是 $TARGET）" >&2
        exit 1
        ;;
esac

NAME="${NAME:-$DEFAULT_NAME}"

if [ "$TARGET" = launcher ] && [ "$WITH_UPDATE" = 1 ]; then
    WANT_TLS=1
else
    WANT_TLS=0
fi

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
READELF="$BIN/llvm-readelf$EXT"

[ -x "$CLANG" ] || { echo "错误: 找不到 $CLANG" >&2; exit 1; }

if [ "$WANT_TLS" = 1 ] && [ ! -d third_party/mbedtls/library ]; then
    echo "错误: 缺少 third_party/mbedtls（引导器依赖它）。" >&2
    echo "  修复: tools/fetch-mbedtls.sh   或   WITH_UPDATE=0 ./build.sh" >&2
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

# 把 mbedTLS 编成静态库（按 ABI 缓存，已编过的 .o 跳过）
build_mbed() {
    local triple="$1" objdir="$2"
    mkdir -p "$objdir"

    local jobs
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

echo "产物  : $NAME（$([ "$TARGET" = launcher ] && echo 引导器 || echo 程序本体)）"
echo "NDK   : $NDK"
echo "clang : $($CLANG --version | head -n1)"
echo "模式  : $([ "$STATIC" = 1 ] && echo '静态链接' || echo '动态链接 bionic')，TLS $([ "$WANT_TLS" = 1 ] && echo 开 || echo 关)"
if [ "$TARGET" = launcher ] && [ -n "${MANIFEST_URL:-}" ]; then
    echo "清单  : $MANIFEST_URL"
fi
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

    COMMON=(-O2 -g0 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations
            -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2)

    DEFS=()
    if [ "$TARGET" = launcher ] && [ -n "${MANIFEST_URL:-}" ]; then
        DEFS+=("-DNT_MANIFEST_URL=${DQ}${MANIFEST_URL}${DQ}")
    fi
    if [ "$TARGET" = payload ]; then
        DEFS+=("-DNT_PAYLOAD=1")
    fi

    INCLUDES=()
    if [ "$WANT_TLS" = 1 ]; then
        INCLUDES+=("-Ithird_party/mbedtls/include")
    fi

    if [ "$STATIC" = 1 ]; then
        FLAGS=("${COMMON[@]}" -static -no-pie)
        LINK=(-static -no-pie -Wl,--gc-sections)
    else
        FLAGS=("${COMMON[@]}" -fPIE)
        LINK=(-fPIE -pie -Wl,--gc-sections)
    fi

    printf '>> %-12s %s\n' "$ABI" "$TRIPLE"

    SRCS=("${SRCS_BASE[@]}")
    EXTRA_LINK=()
    if [ "$WANT_TLS" = 1 ]; then
        OBJDIR="$OUT/obj/$ABI"
        if [ "${FORCE:-0}" = 1 ]; then rm -rf "$OBJDIR"; fi
        build_mbed "$TRIPLE" "$OBJDIR"
        SRCS+=("src/updater.c")
        EXTRA_LINK+=("$OBJDIR/libmbedtls.a" -lm)
    fi

    "$CLANG" --target="$TRIPLE" "${FLAGS[@]}" "${DEFS[@]}" "${INCLUDES[@]}" "${LINK[@]}" \
        -o "$DEST/$NAME" "${SRCS[@]}" "${EXTRA_LINK[@]}"

    "$STRIP" --strip-all "$DEST/$NAME" 2>/dev/null || true

    SIZE=$(wc -c < "$DEST/$NAME" | tr -d ' ')
    echo "   -> $DEST/$NAME  (${SIZE} 字节)"
done

echo
echo "完成。检查 ELF 头:"
"$READELF" -h "$OUT/arm64-v8a/$NAME" 2>/dev/null | sed -n '1,8p' || true
