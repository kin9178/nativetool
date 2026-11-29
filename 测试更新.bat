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
if not exist "%LAUNCHER%" set "LAUNCHER=dist\nativetool"

echo === 1. 推送引导器 ===
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto :fail

echo.
echo === 2. 清空 .nativetool（模拟全新安装）===
"%ADB%" shell rm -rf /data/local/tmp/.nativetool

echo.
echo === 3. 先看版本：应该显示「本体（未安装）」 ===
"%ADB%" shell /data/local/tmp/nativetool --version

echo.
echo === 4. 只更新不启动（公告 → 测速 → 下载 → 存成单文件）===
"%ADB%" shell /data/local/tmp/nativetool --update

echo.
echo === 5. 看看 .nativetool 里有什么 ===
"%ADB%" shell ls -la /data/local/tmp/.nativetool

echo.
echo === 6. 单文件头部（应有 payload.version / payload.len）===
"%ADB%" shell head -6 /data/local/tmp/.nativetool/state

echo.
echo === 7. 密文不是 ELF：前 4 字节不应是 7f 45 4c 46 ===
"%ADB%" shell head -c 4 /data/local/tmp/.nativetool/state
echo.

echo.
echo === 8. 正式启动（应直接进本体菜单）===
"%ADB%" shell -t /data/local/tmp/nativetool

pause
exit /b 0

:fail
echo 出错了。
pause
exit /b 1
