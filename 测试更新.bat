@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

rem ============================================================
rem  测试「引导器自己把本体拉下来」这条链路：
rem    1. 推引导器到手机
rem    2. 删掉手机上的本体和版本号（模拟第一次运行）
rem    3. 运行引导器 —— 它应该自己下载本体、校验、然后启动
rem  前提：手机连了数据线、开了 USB 调试、点了允许。
rem ============================================================

set "ADB="
where adb >nul 2>nul && set "ADB=adb"
if not defined ADB if exist "D:\Android\SDK\platform-tools\adb.exe" set "ADB=D:\Android\SDK\platform-tools\adb.exe"
if not defined ADB if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
if not defined ADB if exist "C:\Android\platform-tools\adb.exe" set "ADB=C:\Android\platform-tools\adb.exe"

if not defined ADB (
  echo [x] 找不到 adb。先装 SDK Platform-Tools，或把它的目录加到 PATH。
  pause
  exit /b 1
)

set "LAUNCHER="
if exist "dist\nativetool-launcher-arm64-v8a" set "LAUNCHER=dist\nativetool-launcher-arm64-v8a"
if not defined LAUNCHER if exist "nativetool-launcher-arm64-v8a" set "LAUNCHER=nativetool-launcher-arm64-v8a"
if not defined LAUNCHER if exist "build\arm64-v8a\nativetool" set "LAUNCHER=build\arm64-v8a\nativetool"

if not defined LAUNCHER (
  echo [x] 找不到引导器文件（nativetool-launcher-arm64-v8a）。
  pause
  exit /b 1
)

echo ===== 1/4 检查设备 =====
"%ADB%" devices
echo.
echo   上面要有一行状态是 device。没有就检查数据线和 USB 调试。
echo.
pause

echo ===== 2/4 推引导器 =====
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto fail
echo.

echo ===== 3/4 清掉本地的本体（模拟第一次运行）=====
"%ADB%" shell rm -f /data/local/tmp/nativetool-payload /data/local/tmp/nativetool.payload.version
"%ADB%" shell ls -l /data/local/tmp/ | findstr nativetool
echo   上面应该只剩 nativetool 一个文件。
echo.
pause

echo ===== 4/4 运行引导器（它应该自己下载本体再启动）=====
echo.
echo   预期输出里能看到「本体还没装」「下载本体 ...」「本体已就绪」。
echo   想退出菜单：输入 0 再回车。
echo.
"%ADB%" shell -t /data/local/tmp/nativetool
echo.
echo   再确认一下版本：
"%ADB%" shell /data/local/tmp/nativetool --version
echo.
pause
exit /b 0

:fail
echo.
echo [x] 失败了。看手机屏幕有没有弹「允许 USB 调试」的框。
pause
exit /b 1
