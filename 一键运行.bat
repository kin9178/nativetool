@echo off
setlocal enabledelayedexpansion
chcp 65001 >nul

set "ADB=adb"
where adb >nul 2>nul || set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
if not exist "%ADB%" set "ADB=D:\Android\SDK\platform-tools\adb.exe"

set "BIN="
for %%f in ("%~dp0dist\nativetool-launcher-arm64-v8a" "%~dp0build\arm64-v8a\nativetool" "%~dp0nativetool") do (
    if exist %%f set "BIN=%%~f"
)
if "%BIN%"=="" (
    echo 找不到编译好的 nativetool，先跑 build.sh
    pause
    exit /b 1
)

"%ADB%" devices
echo.
echo 推送 %BIN%
"%ADB%" push "%BIN%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool
echo.
"%ADB%" shell -t /data/local/tmp/nativetool
goto :eof

:fail
echo 失败：检查 USB 调试是否打开
pause
