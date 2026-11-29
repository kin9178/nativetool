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

echo === 1. 推引导器 ===
"%ADB%" push "%LAUNCHER%" /data/local/tmp/nativetool || goto :fail
"%ADB%" shell chmod 755 /data/local/tmp/nativetool || goto :fail

echo.
echo === 2. 清空 .nativetool，从零开始 ===
"%ADB%" shell rm -rf /data/local/tmp/.nativetool

echo.
echo === 3. 版本与模式 ===
"%ADB%" shell /data/local/tmp/nativetool --version

echo.
echo === 4. 下载密文本体并验证（--update，不启动）===
"%ADB%" shell /data/local/tmp/nativetool --update

echo.
echo === 5. 看看留下了什么 ===
"%ADB%" shell ls -a /data/local/tmp
"%ADB%" shell ls -la /data/local/tmp/.nativetool

echo.
echo === 6. 密文头 4 字节（不该是 7f 45 4c 46）===
"%ADB%" shell od -An -tx1 -N4 /data/local/tmp/.nativetool/nativetool-payload

echo.
echo === 7. 正常运行（引导器解密后内存执行）===
"%ADB%" shell /data/local/tmp/nativetool info

echo.
echo === 8. 用普通方式直接执行密文，必定失败 ===
"%ADB%" shell chmod 755 /data/local/tmp/.nativetool/nativetool-payload
"%ADB%" shell /data/local/tmp/.nativetool/nativetool-payload

pause
exit /b 0

:fail
echo 出错了。
pause
exit /b 1
