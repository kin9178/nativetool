@echo off
chcp 65001 >nul
setlocal

set "ADB=adb"
where adb >nul 2>nul
if errorlevel 1 (
  if exist "D:\Android\SDK\platform-tools\adb.exe" (
    set "ADB=D:\Android\SDK\platform-tools\adb.exe"
  ) else if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" (
    set "ADB=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
  ) else (
    echo 找不到 adb。
    pause
    exit /b 1
  )
)

set "LAUNCHER=build\arm64-v8a\nativetool"
if not exist "%LAUNCHER%" set "LAUNCHER=dist\nativetool-launcher-arm64-v8a"

echo === 1. 推一个新的引导器 ===
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto :fail

echo.
echo === 2. 清掉 .nativetool（模拟"干干净净一开始"）===
"%ADB%" shell rm -rf /data/local/tmp/.nativetool

echo.
echo === 3. 看看本地有什么 ===
"%ADB%" shell ls -a /data/local/tmp

echo.
echo === 4. --version（应该是 云 模式）===
"%ADB%" shell /data/local/tmp/nativetool --version

echo.
echo === 5. --update（只验证云端本体，不落地）===
"%ADB%" shell /data/local/tmp/nativetool --update

echo.
echo === 6. 真正启动一次（内存执行本体）===
"%ADB%" shell -t /data/local/tmp/nativetool

echo.
echo === 7. 再看一眼：应该还是没有 payload 文件 ===
"%ADB%" shell ls -a /data/local/tmp
"%ADB%" shell ls -a /data/local/tmp/.nativetool

pause
exit /b 0

:fail
echo 出错了。
pause
exit /b 1
