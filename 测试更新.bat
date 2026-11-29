@echo off
setlocal enabledelayedexpansion
chcp 65001 >nul

set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
if not exist "%ADB%" set "ADB=D:\Android\SDK\platform-tools\adb.exe"
set "BIN=%~dp0build\arm64-v8a\nativetool"
if not exist "%BIN%" set "BIN=%~dp0dist\nativetool-launcher-arm64-v8a"

echo [1/6] 推送启动器
"%ADB%" push "%BIN%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool

echo.
echo [2/6] 版本
"%ADB%" shell /data/local/tmp/nativetool --version

echo.
echo [3/6] 测速（只看节点）
"%ADB%" shell /data/local/tmp/nativetool --nodes

echo.
echo [4/6] 正常启动（自动拉本体并运行）
"%ADB%" shell -t /data/local/tmp/nativetool

echo.
echo [5/6] 磁盘上应该只有一个本体文件
"%ADB%" shell ls -l /data/local/tmp/.nativetool

echo.
echo [6/6] 断网启动（--offline 直接跑本地本体）
"%ADB%" shell -t /data/local/tmp/nativetool --offline

echo.
echo 全部完成
pause
goto :eof

:fail
echo 失败：检查 USB 调试是否打开
pause
