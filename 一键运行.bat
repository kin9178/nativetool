@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

rem ============================================================
rem  用法：把这个 bat 和下载下来的 nativetool-arm64-v8a 放在同一个文件夹，
rem        双击本文件。它会自己找 adb、推程序到手机、然后进菜单。
rem  前提：手机开了「开发者选项 -> USB 调试」，数据线连着电脑，
rem        手机上弹出「允许 USB 调试吗」时点「允许」。
rem ============================================================

set "ADB="
where adb >nul 2>nul && set "ADB=adb"
if not defined ADB if exist "D:\Android\SDK\platform-tools\adb.exe" set "ADB=D:\Android\SDK\platform-tools\adb.exe"
if not defined ADB if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
if not defined ADB if exist "C:\Android\platform-tools\adb.exe" set "ADB=C:\Android\platform-tools\adb.exe"

if not defined ADB (
  echo.
  echo [x] 找不到 adb。
  echo     请先装 Android SDK Platform-Tools，或把 adb 所在的文件夹加到 PATH。
  echo     也可以右键编辑本文件，把上面某个路径改成你电脑上 adb.exe 的位置。
  echo.
  pause
  exit /b 1
)

set "LAUNCHER="
if exist "dist\nativetool-launcher-arm64-v8a" set "LAUNCHER=dist\nativetool-launcher-arm64-v8a"
if not defined LAUNCHER if exist "nativetool-launcher-arm64-v8a" set "LAUNCHER=nativetool-launcher-arm64-v8a"
if not defined LAUNCHER if exist "build\arm64-v8a\nativetool" set "LAUNCHER=build\arm64-v8a\nativetool"
if not defined LAUNCHER if exist "nativetool" set "LAUNCHER=nativetool"

set "PAYLOAD="
if exist "dist\nativetool-payload-arm64-v8a" set "PAYLOAD=dist\nativetool-payload-arm64-v8a"
if not defined PAYLOAD if exist "nativetool-payload-arm64-v8a" set "PAYLOAD=nativetool-payload-arm64-v8a"
if not defined PAYLOAD if exist "build\arm64-v8a\nativetool-payload" set "PAYLOAD=build\arm64-v8a\nativetool-payload"
if not defined PAYLOAD if exist "nativetool-payload" set "PAYLOAD=nativetool-payload"

if not defined LAUNCHER (
  echo.
  echo [x] 这个文件夹里没有引导器。
  echo     把 nativetool-launcher-arm64-v8a 下载到本文件夹，和这个 bat 放一起。
  echo.
  pause
  exit /b 1
)

echo 引导器: %LAUNCHER%
if defined PAYLOAD (echo 本体  : %PAYLOAD%) else (echo 本体  : 没带，首次运行会自己从 GitHub 拉)
echo.

echo 使用的文件: %ELF%
echo.

echo ===== 1/3 检查设备 =====
"%ADB%" devices
echo.
echo 上面应该列出你的手机，状态是 device。
echo   如果显示 unauthorized: 看手机屏幕，点「允许」。
echo   如果列表是空的: 换根数据线 / 换个 USB 口 / 确认 USB 调试开了。
echo.
pause

echo ===== 2/3 推送程序到手机 =====
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto fail
if defined PAYLOAD (
  "%ADB%" push "%PAYLOAD%" /data/local/tmp/nativetool-payload || goto fail
  "%ADB%" shell chmod 755 /data/local/tmp/nativetool-payload || goto fail
)
echo.

echo ===== 3/3 运行（不带参数，直接进菜单）=====
echo.
echo 想退出菜单：输入 0 再回车。
echo.
"%ADB%" shell -t /data/local/tmp/nativetool
echo.
pause
exit /b 0

:fail
echo.
echo [x] 推送失败。常见原因：
echo     1. 手机没连上，或没点「允许 USB 调试」
echo     2. 手机是 32 位的（极少见）
echo     3. 数据线只能充电，不能传数据
echo.
pause
exit /b 1
