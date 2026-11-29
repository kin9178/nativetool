@echo off
chcp 65001 >nul
setlocal

rem 找到 adb
set "ADB=adb"
where adb >nul 2>nul
if errorlevel 1 (
  if exist "D:\Android\SDK\platform-tools\adb.exe" (
    set "ADB=D:\Android\SDK\platform-tools\adb.exe"
  ) else if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" (
    set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
  ) else (
    echo 找不到 adb，请把 platform-tools 加进 PATH 或改这个脚本。
    pause
    exit /b 1
  )
)

set "BIN=build\arm64-v8a\nativetool"
if not exist "%BIN%" set "BIN=dist\nativetool-arm64-v8a"
if not exist "%BIN%" (
  echo 没找到编译好的 arm64-v8a 程序，先跑 build.sh
  pause
  exit /b 1
)

echo 推送 %BIN% ...
"%ADB%" push "%BIN%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto :fail

echo.
echo [1] 当前版本
"%ADB%" shell /data/local/tmp/nativetool version
echo.
echo [2] 检查并安装更新（进度条会在这步动）
"%ADB%" shell /data/local/tmp/nativetool update
echo.
echo [3] 磁盘上不该有多余文件（本体只在内存里）
"%ADB%" shell ls -la /data/local/tmp/.nativetool 2^>^&1 | findstr /i "No such" ^&^& echo   OK: 没有 .nativetool 目录
echo.
echo [4] 更新后版本（应该和网上 release 一致）
"%ADB%" shell /data/local/tmp/nativetool version
echo.
echo [5] 进菜单（按 0 退出）
"%ADB%" shell -t /data/local/tmp/nativetool
pause
exit /b 0

:fail
echo 出错了，检查手机是否连上、是否允许 USB 调试。
pause
