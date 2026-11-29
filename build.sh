#!/usr/bin/env bash
#
# 用 Android NDK 的 clang 交叉编译出独立的 Android ELF 可执行文件。
# 不需要 gradle、不需要 APK、不需要 Java。
#
# 两个产物：
#   nativetool          引导器（~590KB，带 TLS）—— 更新自己 + 取本体 + 内存执行
#   nativetool-payload  本体（~11KB，无网络代码）—— 由引导器从内存直接执行，不落盘
#
# 用法:
#   ./build.sh                     只编引导器
#   TARGET=payload ./build.sh      只编本体
#   TARGET=both    ./build.sh      两个都编
#   STATIC=1       ./build.sh      静态链接（引导器也能编，体积会到 ~900KB）
#   MANIFEST_URL=https://... ./build.sh   换清单地址（只影响引导器）
#   ABIS="arm64-v8a" ./build.sh  API=24 ./build.sh  FORCE=1 ./build.sh
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

OUT="${OUT:-build}"
API="${API:-21}"
ABIS="${ABIS:-arm64-v8a}"
STATIC="${STATIC:-0}"
TARGET="${TARGET:-launcher}"

# 默认清单地址编进引导器：设备上直接跑就有更新源，不用设环境变量。
# 换仓库时改这里，或构建时 MANIFEST_URL=https://... ./build.sh 覆盖。
MANIFEST_URL="${MANIFEST_URL:-https://github.com/kin9178/nativetool/releases/latest/download/latest.txt}"
DQ='"'

case "$TARGET" in
    launcher) TARGETS="launcher" ;;
    payload)  TARGETS="payload" ;;
    both)     TARGETS="launcher payload" ;;
    *) echo "错误: TARGET 只能是 launcher / payload / both（当前: $TARGET）" >&2; exit 2 ;;
esac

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

case "$TARGETS" in *launcher*)
    if [ ! -d third_party/mbedtls/library ]; then
        echo "错误: 缺少 third_party/mbedtls（引导器需要它做 HTTPS）。" >&2
        echo "  修复: tools/fetch-mbedtls.sh   或   TARGET=payload ./build.sh" >&2
        exit 1
    fi
;; esac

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

echo "产物  : $TARGETS"
echo "NDK   : $NDK"
echo "clang : $($CLANG --version | head -n1)"
echo "模式  : $([ "$STATIC" = 1 ] && echo '静态链接' || echo '动态链接 bionic')"
echo "清单  : $MANIFEST_URL"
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

    for T in $TARGETS; do
        if [ "$T" = launcher ]; then
            NAME="nativetool"
            SRCS=(src/launcher.c)
            NEED_TLS=1
        else
            NAME="nativetool-payload"
            SRCS=(src/main.c)
            NEED_TLS=0
        fi

        COMMON=(-O2 -g0 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations
                -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2)

        DEFS=()
        INCLUDES=()
        EXTRA_LINK=()

        if [ "$NEED_TLS" = 1 ]; then
            DEFS+=("-DNT_MANIFEST_URL=${DQ}${MANIFEST_URL}${DQ}")
            INCLUDES+=("-Ithird_party/mbedtls/include")
            OBJDIR="$OUT/obj/$ABI"
            if [ "${FORCE:-0}" = 1 ]; then rm -rf "$OBJDIR"; fi
            build_mbed "$TRIPLE" "$OBJDIR"
            SRCS+=(src/updater.c)
            EXTRA_LINK+=("$OBJDIR/libmbedtls.a" -lm)
        fi

        if [ "$STATIC" = 1 ]; then
            FLAGS=("${COMMON[@]}" -static -no-pie)
            LINK=(-static -no-pie -Wl,--gc-sections)
        else
            FLAGS=("${COMMON[@]}" -fPIE)
            LINK=(-fPIE -pie -Wl,--gc-sections)
        fi

        printf '>> %-12s %-18s %s\n' "$ABI" "$NAME" "$TRIPLE"

        "$CLANG" --target="$TRIPLE" "${FLAGS[@]}" "${DEFS[@]}" "${INCLUDES[@]}" "${LINK[@]}" \
            -o "$DEST/$NAME" "${SRCS[@]}" "${EXTRA_LINK[@]}"

        "$STRIP" --strip-all "$DEST/$NAME" 2>/dev/null || true

        SIZE=$(wc -c < "$DEST/$NAME" | tr -d ' ')
        echo "   -> $DEST/$NAME  (${SIZE} 字节)"
    done
done

echo
echo "完成。检查 ELF 头:"
for T in $TARGETS; do
    if [ "$T" = launcher ]; then N=nativetool; else N=nativetool-payload; fi
    [ -f "$OUT/arm64-v8a/$N" ] && "$READELF" -h "$OUT/arm64-v8a/$N" 2>/dev/null | sed -n '1,6p'
done
