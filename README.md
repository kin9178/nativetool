# nativetool —— 一个会自己更新的 Android ELF 程序

不用 APK、不用 Java、不用 Android Studio。产物就是一个 ELF 可执行文件，
在手机终端里 `./nativetool` 就能跑；有新版本时它自己从 GitHub 下载并替换自己，
然后重启成新版。

```
  nativetool 5.1.0  ·  arm64-v8a
  ────────────────────────────────────────────
  1  设备信息          2  检查并安装更新
  3  下载节点          4  版本
  5  帮助              0  退出
  ────────────────────────────────────────────
  选择 [0-5，回车 = 1]:
```

## 30 秒上手

```bash
# 电脑上：编出 arm64-v8a 版本（需要 NDK）
./tools/fetch-mbedtls.sh     # 第一次要拉 mbedTLS（HTTPS 用）
./build.sh                   # 产物 build/arm64-v8a/nativetool

# 推进手机
adb push build/arm64-v8a/nativetool /data/local/tmp/nativetool
adb shell chmod 755 /data/local/tmp/nativetool
adb shell -t /data/local/tmp/nativetool    # -t 给终端，菜单才能交互
```

- 手机本机运行：`/data/local/tmp/nativetool`
- 静态版（不依赖设备 libc）：`STATIC=1 ./build.sh`，产物约 900KB，可直接拷到任何 ABI 匹配的机器
- 只想要 10KB 的纯业务 demo（不带更新）：`WITH_UPDATE=0 ./build.sh`

Windows 上双击 `一键运行.bat` 会自动找 `adb`、推送、进菜单；`测试更新.bat` 跑一遍「看版本 → 更新 → 再版本」。

## 不带参数时它做什么（顺序固定）

1. **打印公告**：拉 `notice.txt`，有内容就打在左边一条竖线后面
2. **选节点**：并发测「直连 / gh-proxy / ghfast / ghproxy.net」，把每个的毫秒数排成一列，
   **由你输入编号挑一个**（回车 = 当前那个），只影响这次运行，不写配置文件
3. **检查更新**：比清单里的 `version` 和自身 `NT_VERSION`，有新版就下载
   → sha256 校验 → 校验 ELF 头 → 写 `.new.<pid>` → `rename()` 原子替换 → `execv` 重启成新版
4. **进菜单**：数字选功能，回车默认「设备信息」

任何一步失败都不影响进菜单，只是把原因打印出来。

## 自更新是怎么做的

一个文件替换自己，靠这几件事：

| 环节 | 做法 |
| --- | --- |
| 找到自己 | `/proc/self/exe` 的真实路径（不是 argv[0]） |
| 下载 | mbedTLS 裸 https，验证书链（系统 CA 目录），支持 302 / chunked |
| 校验 | 清单里的 `sha256` 和文件实际哈希比对，再确认 ELF magic 与 `e_machine` |
| 替换 | 写到 `<自己>.new.<pid>` → `chmod 0755` → `rename()` 覆盖原文件 |
| 生效 | 新映像已在磁盘上，`execv()` 自己，进程换成新版 |

为什么是「写新文件 + rename」而不是直接覆盖正在运行的那个文件：
Linux 对正在运行的可执行文件返回 `ETXTBSY`。

## 清单格式（`latest.txt`，纯文本）

```
version=5.0.0
arm64-v8a.url=https://github.com/kin9178/nativetool/releases/latest/download/nativetool-arm64-v8a
arm64-v8a.sha256=a06f60fa83f57265b02083e5e355c69127eea61d23217fb24f9d7d163b2a1374
```

- 用 `text/plain` 而不是 JSON：包里不用带 JSON 解析器
- `releases/latest/download/<文件名>` 永远指向最新那次 Release，URL 不用变
- 换仓库/换组织只改 `build.sh` 里的 `MANIFEST_URL` 默认值（或构建时覆盖）

## 下载节点（国内网络）

启动时测速后由你选；菜单 `3` 可以重新测速、重新选。选择只活在当前进程里，不落盘。

```
  1  直连 GitHub          42 ms
  2  gh-proxy            118 ms
  3  ghfast               64 ms
  4  ghproxy.net          不通
  选择节点 [1-4]（回车 = 1 直连 GitHub）:
```

| 节点 | 前缀 |
| --- | --- |
| 直连 GitHub | 空 |
| gh-proxy | `https://gh-proxy.com/` |
| ghfast | `https://ghfast.top/` |
| ghproxy.net | `https://ghproxy.net/` |

也可用环境变量一次性覆盖清单地址：
`NATIVETOOL_MANIFEST=https://gh-proxy.com/https://github.com/.../latest.txt ./nativetool`

**安全提醒**：镜像会看到你全部流量；清单和二进制同源时，sha256 等于自己证明自己。
要防篡改，得把期望哈希写死在代码里（本项目没这么做，因为它本来就是个自更新下载器）。

## 下载进度

只在终端里画（`isatty(1)`），格式：

```
  [#####################-----] 52%   6.1 / 11.8 MB   1.84 MB/s  剩  2s
```

- 有 `Content-Length` 才有百分比，chunked / 压过的响应只显示已下载字节 + 速度
- 节流 200ms，不会把 `adb shell` 刷爆

## 公告

仓库根目录放一个 `notice.txt`，发版时会被一起传上去；程序每次启动读它并打框。
没有这个文件就什么都不显示。

## 文件布局

设备上只推一个文件，运行时也只在原文件旁边临时出现一个 `.new.<pid>`（rename 后即消失）：

```
/data/local/tmp/nativetool                 # 唯一的文件
/data/local/tmp/nativetool.new.12345       # 更新瞬间才有，rename 后没了
```

没有配置目录、没有缓存二进制、没有版本文件。

## 构建

```bash
./tools/fetch-mbedtls.sh                 # 首次拉 mbedTLS 3.6.2
./build.sh                               # 默认 arm64-v8a
ABIS="arm64-v8a armeabi-v7a x86_64" ./build.sh
STATIC=1 ./build.sh                      # 静态链接
WITH_UPDATE=0 ./build.sh                 # 不带 TLS，~10KB
```

依赖：Android NDK（r21+，clang）。不需要 cmake/make/gradle/java。

## 发布（GitHub 当服务器）

```bash
GH_REPO=你的名/你的仓库 ./tools/make-release.sh
# 产出 dist/latest.txt + dist/nativetool-arm64-v8a
gh release create v5.0.0 dist/* --title "5.0.0" --notes "release 5.0.0"
```

推 tag 也会自动发版（`.github/workflows/release.yml`）：
`git tag v5.0.1 && git push origin v5.0.1`，GitHub Actions 编译、生成清单、建 Release。

## 命令

| 命令 | 作用 |
| --- | --- |
| （无参数，终端里） | 公告 → 测速 → 检查更新 → 菜单 |
| `info` | 设备 / 进程信息 |
| `update [--check]` | 检查并更新自己（`--force` 强制重下） |
| `nodes` | 下载节点 + 测速 |
| `cat <文件>` | 按字节输出文件 |
| `ls [目录]` | 列目录 |
| `sleep <秒>` | 休眠 |
| `version` | 版本号 |
| `help` | 帮助 |

## 常见问题

**`Permission denied` / `Bad system call`**
不要把程序放在 `/sdcard`（那是 `noexec`）。用 `/data/local/tmp` 或应用私有目录。
Android 10+ 应用沙箱里执行自己下载的文件会被 W^X 拦（`SELinux` / `execve` 返回 `EACCES`），
这时需要 `/data/local/tmp` 这类可执行目录，或者用 root / Magisk。

**`连不上 github.com:443`**
没网或被墙。手机开代理/VPN，或在菜单里选一个能通的镜像节点。

**更新完还是旧版本**
替换成功但没重启。`update` 之后重新执行一次 `./nativetool` 就是新版（菜单里选 2 会自动重启）。

**`exec format error`**
ABI 不匹配。手机几乎都是 `arm64-v8a`，老设备是 `armeabi-v7a`。

**升级后在旧文件旁边留了 `.new.<pid>`**
进程在 rename 前被杀了。手动删掉即可，不影响运行。

## 限制

- 只支持 Android 5.0+（API 21+）；需要 `/data/local/tmp` 可写可执行
- 更新依赖 GitHub（或镜像）可达；离线时只能用当前版本
- 没有代码签名校验，只有 sha256（见上面的镜像安全提醒）
- 首次运行没有「更新自己」的旧版本可用：要让用户从旧版升到新版，旧版得是同一个自更新程序
