# nativetool —— 一个会自己更新的 Android ELF

不用 APK、不用 Java、不用 Android Studio。两个 ELF，手机终端里 `./nativetool` 就能跑：

| 文件 | 是什么 | 大小 |
| --- | --- | --- |
| `nativetool` | **引导器**：公告 → 选节点 → 更新自己 → 取本体 → 内存执行 | ~580 KB（带 TLS） |
| `nativetool-payload` | **本体**：真正的功能代码，不带任何网络逻辑 | ~12 KB |

本体**从不落盘**：引导器把它下载到内存，校验、解密，再用 `memfd` 直接执行。
磁盘上只有引导器这一个文件，没有配置、没有缓存、没有版本号文件。

```
  nativetool 5.4.0  ·  arm64-v8a
  ────────────────────────────────────────────
  ▌ 公告
  ▌ v5.4.0：引导器只负责取本体，本体只在内存里运行

  · 拉取清单
  1  直连 GitHub       132 ms
  2  gh-proxy          204 ms
  3  ghfast            180 ms
  4  ghproxy.net        61 ms
  选择节点 [1-4]（回车 = 4 ghproxy.net，t = 测速）: 4
  · 下载本体 5.4.0
   [################----]  78%  9.6/12.1 KB  42.1 KB/s
  ✓ 本体就绪（12384 字节，内存中）

  1  设备信息          2  版本
  3  帮助              0  退出
  ────────────────────────────────────────────
  选择 [0-3，回车 = 1]:
```

## 30 秒上手

```bash
# 电脑上：编出两个产物（需要 NDK）
./tools/fetch-mbedtls.sh     # 第一次要拉 mbedTLS
TARGET=both ./build.sh       # → build/arm64-v8a/nativetool 和 nativetool-payload

# 只推引导器（本体它自己会取）
adb push build/arm64-v8a/nativetool /data/local/tmp/nativetool
adb shell chmod 755 /data/local/tmp/nativetool
adb shell -t /data/local/tmp/nativetool    # -t 给终端，菜单才能交互
```

Windows 上双击 `一键运行.bat` 自动找 `adb` 并推送；`测试更新.bat` 会顺带确认
`/data/local/tmp/.nativetool` **不存在**（本体确实没落盘）。

## 不带参数时它做什么

1. **公告**：拉同目录的 `notice.txt`，左竖线打出来
2. **选节点**：列出「直连 / gh-proxy / ghfast / ghproxy.net」，手动选，`t` 测速
3. **自更新**：清单里 `version` 比自身新就下载 → sha256 → ELF 头 → `rename()` → `execv` 自己
4. **取本体**：`payload.<abi>.enc.url` → 下载 → sha256 → AES-256-CBC 解密 → ELF 头校验
5. **执行本体**：`memfd_create` → 写入 → `execv("/proc/self/fd/N")`，argv 原样透传

任何一步失败都只说原因，不会乱改磁盘。

## 清单格式（`latest.txt`，纯文本）

```
version=5.4.0
arm64-v8a.url=https://github.com/kin9178/nativetool/releases/latest/download/nativetool-arm64-v8a
arm64-v8a.sha256=d0fa9d5d…

payload.version=5.4.0
payload.arm64-v8a.url=https://github.com/kin9178/nativetool/releases/latest/download/nativetool-payload-arm64-v8a
payload.arm64-v8a.sha256=1263b3a3…
payload.arm64-v8a.enc.url=https://github.com/kin9178/nativetool/releases/latest/download/nativetool-payload-arm64-v8a.enc
payload.arm64-v8a.enc.sha256=9cf51904…
```

- 引导器读 `version` + `<abi>.url/.sha256`；本体读 `payload.*`
- 有 `.enc` 就用密文并解密；没有就退回明文
- 纯文本而不是 JSON：包里不用带 JSON 解析器

## 本体为什么要加密

防止有人把 `nativetool-payload` 直接拿去执行或静态改。格式是 `IV(16 字节) || AES-256-CBC 密文`，
密钥编在引导器里（`src/updater.c` 的 `NT_PAYLOAD_KEY`）。

**这只是混淆，不是密码学保护**：拿到引导器二进制就能把密钥抠出来。

## 下载节点（国内网络）

`github.com:443` 在国内常被污染成 Cloudflare 地址，直连超时。4 个节点：

| # | 名称 | 地址前缀 |
| --- | --- | --- |
| 1 | 直连 GitHub | （空） |
| 2 | gh-proxy | `https://gh-proxy.com/` |
| 3 | ghfast | `https://ghfast.top/` |
| 4 | ghproxy.net | `https://ghproxy.net/` |

选择只影响本次运行，不写文件（`nativetool nodes` 单独进这个界面）。

## 下载进度

- 一行原地重画：`[######----]  62%  7.3/11.8 KB  1.84 KB/s`
- 宽度按终端列数自适应；管道 / 重定向时不画
- 结束时把整行擦掉，后面的输出接着打

## 文件布局

| 位置 | 内容 |
| --- | --- |
| `/data/local/tmp/nativetool` | 引导器，唯一的常驻文件 |
| `/data/local/tmp/.nativetool/` | **不应该存在**（内存执行，不留缓存） |
| 内存 | 本体（`memfd`，进程退出即释放） |

## 构建

```bash
./build.sh                 # 只编引导器
TARGET=payload ./build.sh  # 只编本体
TARGET=both ./build.sh     # 两个都编
ABIS="arm64-v8a" ./build.sh
STATIC=1 ./build.sh        # 静态链接（引导器约 900 KB）
MANIFEST_URL=https://... ./build.sh
```

需要 NDK（自动找 `$ANDROID_NDK_HOME`、`/d/Android/NDK`、`$SDK/ndk/*`）。

## 发布

```bash
GH_REPO=kin9178/nativetool ./tools/make-release.sh
gh release create v5.4.0 dist/* --title "5.4.0" --notes "..."
```

会打三个文件加清单：`nativetool-<abi>`、`nativetool-payload-<abi>`、`nativetool-payload-<abi>.enc`、`latest.txt`。
推 tag 后 GitHub Actions 也会自动做同样的事（`.github/workflows/release.yml`）。

## 命令

| 命令 | 说明 |
| --- | --- |
| `nativetool` | 完整流程（公告 → 节点 → 更新 → 取本体 → 运行） |
| `nativetool version` | 引导器版本 |
| `nativetool nodes` | 节点选择 / 测速 |
| `nativetool update` | 只更新引导器 |
| `nativetool help` | 帮助 |
| `nativetool info` | 透传给本体：设备/进程信息 |
| `nativetool cat <文件>` / `ls` / `sleep` | 透传给本体 |

## 常见问题

**Q：本体跑完就没了，下次还要再下载？**
是。只有 12 KB，走镜像通常几十毫秒。换来的是磁盘零残留。

**Q：离线能用吗？**
不能。引导器每次启动都要拉清单和本体。

**Q：`memfd` 被拦怎么办？**
Android 10+ 的 W^X 一般允许 `memfd_create` + `execv("/proc/self/fd/N")`；
如果被 SELinux 拦，引导器会打印 `内存执行被系统拦下`。此时只能退回落盘方案（改代码）。

**Q：换仓库怎么做？**
改 `build.sh` 里的 `MANIFEST_URL` 默认值，或构建时传 `MANIFEST_URL=`。

## 限制

- 必须 PIE（Android 5.0+ 拒绝非 PIE 可执行文件）
- `/sdcard` 是 `noexec`，别在那儿跑
- 首次运行需要网络（要拉清单和本体）
- 引导器用系统 CA 校验证书；装了自定义 root CA 的设备也能用
