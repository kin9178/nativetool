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
    echo 找不到 adb，把 platform-tools 加进 PATH 或改这个脚本。
    pause
    exit /b 1
  )
)

set "LAUNCHER=build\arm64-v8a\nativetool"
if not exist "%LAUNCHER%" set "LAUNCHER=dist\nativetool-launcher-arm64-v8a"
if not exist "%LAUNCHER%" (
  echo 没找到编译好的 arm64-v8a 程序，先跑 build.sh
  pause
  exit /b 1
)

echo 推引导器 %LAUNCHER% ...
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto :fail

echo.
echo 启动（本体从云端取，不落地）
"%ADB%" shell -t /data/local/tmp/nativetool
pause
exit /b 0

:fail
echo 出错了，检查手机是否连上、是否允许 USB 调试。
pause
exit /b 1
