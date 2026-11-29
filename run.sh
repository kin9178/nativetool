#!/usr/bin/env bash
#
# 把编译好的 ELF 推到设备并在设备端执行。
# 前提: 设备已开 USB 调试并授权（adb devices 能看到设备）。
#
# 用法:
#   ./run.sh                    推送 arm64-v8a 版本并执行 info
#   ABI=x86_64 ./run.sh         指定 ABI（模拟器用 x86_64）
#   ./run.sh ls /sdcard         传给程序的参数
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

ADB="${ADB:-}"
if [ -z "$ADB" ]; then
    if command -v adb >/dev/null 2>&1; then
        ADB=adb
    elif [ -x "/d/Android/SDK/platform-tools/adb.exe" ]; then
        ADB="/d/Android/SDK/platform-tools/adb.exe"
    elif [ -x "${LOCALAPPDATA:-/nonexistent}/Android/Sdk/platform-tools/adb.exe" ]; then
        ADB="${LOCALAPPDATA}/Android/Sdk/platform-tools/adb.exe"
    else
        echo "错误: 找不到 adb，请设置 ADB=/path/to/adb" >&2
        exit 1
    fi
fi
NAME="${NAME:-nativetool}"
ABI="${ABI:-arm64-v8a}"
REMOTE_DIR="${REMOTE_DIR:-/data/local/tmp}"

LOCAL="$ROOT/build/$ABI/$NAME"
[ -f "$LOCAL" ] || { echo "错误: 找不到 $LOCAL，先运行 ./build.sh" >&2; exit 1; }

echo ">> adb push $LOCAL $REMOTE_DIR/$NAME"
"$ADB" push "$LOCAL" "$REMOTE_DIR/$NAME"
"$ADB" shell "chmod 755 $REMOTE_DIR/$NAME"

if [ $# -eq 0 ]; then
    echo ">> 执行: $REMOTE_DIR/$NAME  （不带参数 = 菜单）"
    exec "$ADB" shell -t "$REMOTE_DIR/$NAME"
fi

echo ">> 执行: $REMOTE_DIR/$NAME $*"
exec "$ADB" shell "cd $REMOTE_DIR && ./$NAME $*"
