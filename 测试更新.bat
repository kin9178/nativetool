@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

rem ============================================================
rem  测试「自更新」：先装一个旧的 1.0.0，然后让它自己更新到最新版。
rem  用法：把 测试更新.bat 和 nativetool-arm64-v8a-1.0.0 放同一个文件夹，双击。
rem  前提：手机开了 USB 调试、已授权、能上网（能访问 github.com）。
rem ============================================================

set "ADB="
where adb >nul 2>nul && set "ADB=adb"
if not defined ADB if exist "D:\Android\SDK\platform-tools\adb.exe" set "ADB=D:\Android\SDK\platform-tools\adb.exe"
if not defined ADB if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
if not defined ADB if exist "C:\Android\platform-tools\adb.exe" set "ADB=C:\Android\platform-tools\adb.exe"

if not defined ADB (
  echo [x] 找不到 adb。请装 Platform-Tools 或把 adb 加到 PATH。
  pause
  exit /b 1
)

if not exist "nativetool-arm64-v8a-1.0.0" (
  echo [x] 找不到 nativetool-arm64-v8a-1.0.0，请把它和本文件放同一个文件夹。
  pause
  exit /b 1
)

echo ===== 0/4 检查设备 =====
"%ADB%" devices
echo.

echo ===== 1/4 装旧版 1.0.0 =====
"%ADB%" push "nativetool-arm64-v8a-1.0.0" /data/local/tmp/nativetool || goto fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto fail
echo 更新前版本:
"%ADB%" shell /data/local/tmp/nativetool version
echo.

echo ===== 2/4 让它自己更新（这一步会下载并替换自己）=====
"%ADB%" shell -t /data/local/tmp/nativetool update
echo.

echo ===== 3/4 更新后再看版本 =====
"%ADB%" shell /data/local/tmp/nativetool version
echo.

echo ===== 4/4 直接进菜单看看 =====
"%ADB%" shell -t /data/local/tmp/nativetool
echo.
pause
exit /b 0

:fail
echo [x] 推送失败：确认手机连上、USB 调试已允许、数据线能传数据。
pause
exit /b 1
