# Android 原生 ELF（无 APK / 无 Java）

一个普通 C 程序，用 NDK 交叉编译成 Android ABI 的可执行文件，由设备端 shell 直接运行。
没有 gradle，没有 APK，没有 dex，没有 Java。内置 HTTPS 客户端，**能对着 GitHub Releases 自更新**。

本机已验证编译（NDK r30 / clang 21）：

| 产物 | 大小 | 说明 |
| --- | --- | --- |
| `build/arm64-v8a/nativetool` | 580904 B | 动态链接 bionic，内置 mbedTLS（更新用）—— **默认只编这一个** |
| 其它 ABI | 523680 / 598416 B | 32 位真机 / 模拟器，需要时用 `ABIS=...` 显式指定 |
| `WITH_UPDATE=0` 编出来的版本 | ~10 KB | 只保留 info / cat / ls / sleep |
| `STATIC=1` 编出来的版本 | ~1.1 MB | 完全静态，无 interpreter、无 NEEDED |

## 目录

```
android-elf/
├── src/main.c            子命令：info / cat / ls / sleep / update
├── src/updater.c         内置 HTTPS + 清单 + 校验 + 原子替换
├── src/version.h         版本号与 ABI（发布前改这里）
├── build.sh              交叉编译（自动找 NDK，按 ABI 缓存 mbedTLS）
├── run.sh                adb push + chmod + 执行
├── update.sh             设备端纯 shell 更新（有 curl/wget 时用，不需要重编）
├── tools/fetch-mbedtls.sh    拉 mbedTLS 源码
├── tools/make-release.sh     打 Release 包 + 生成清单
└── third_party/mbedtls/      已下载好的 mbedTLS 3.6.2
```

## 构建

```bash
./build.sh                             # 只编 arm64-v8a，带更新功能
WITH_UPDATE=0 ./build.sh               # 10KB 精简版
ABIS="armeabi-v7a x86_64" ./build.sh   # 需要其它 ABI 时显式列出
STATIC=1 ./build.sh               # 静态链接
```

核心仍是一条 clang 命令，mbedTLS 只是多编几十个 `.c`（首次约 1 分钟，之后按 ABI 缓存）：

```bash
$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang \
  --target=aarch64-linux-android21 -O2 -fPIE -pie \
  -Ithird_party/mbedtls/include \
  -o nativetool src/main.c src/updater.c build/obj/arm64-v8a/libmbedtls.a -lm
```

## 运行

```bash
adb push build/arm64-v8a/nativetool /data/local/tmp/
adb shell chmod 755 /data/local/tmp/nativetool
adb shell -t /data/local/tmp/nativetool      # 不带参数，什么都不用选
```

**0 个参数，全自动**，启动顺序固定为：

```
┌─ 公告（本地缓存，秒出）
│
│  测速选节点
│  ──────────────────────────
│   1  直连 GitHub   1234 ms
│   2  gh-proxy        45 ms   ← 用这个
│   3  ghfast         212 ms
│   4  ghproxy.net   3180 ms
│   5  gitmirror      不通
│   6  ghproxy.cc     不通
│
│  引导器有新版本 2.0.1，正在更新...
│  引导器已更新，直接重启进新版本
│
│  下载本体 3.0.0...
│  本体已存进 /data/local/tmp/.nativetool/state（11504 字节，就一个文件）
│
└─ 本体菜单
```

四个动作全自动，**没有任何需要按键的地方**：

1. **公告先显示** —— 打的是上次缓存的公告，不等网络，联网后再拉一次，有变化才重打
2. **自动测速选节点** —— 6 个节点并发握手测速，3 秒封顶，直接选最快的写进配置
3. **引导器自更新后立刻跑新版本** —— 下载校验完 `execv` 自己，不等下一次启动
4. **本体收成一个文件** —— 密文和版本号一起写进 `.nativetool/state`，不是一堆散文件

不想要测速（比如本来就知道哪个快）：`nativetool --no-node-test`

必须放 `/data/local/tmp`：SELinux 上下文 `shell_data_file`，`shell` 用户可执行；`/sdcard` 是 noexec。

**不想记命令**：双击 `一键运行.bat`（和 `nativetool` 放同一个文件夹），它自己找 adb、推送、启动。

---

# 远程更新：用 GitHub 当服务器

**可以，而且不用自己维护任何服务。** GitHub Releases 就是免费的静态文件托管：

```
https://github.com/<owner>/<repo>/releases/latest/download/<asset>
```

这条链接有三个好处：

1. **不走 API**，所以没有 60 次/小时的限流；`latest/download` 是一个 302 跳转，直接给你文件。
2. **URL 永久不变**，你发多少版，设备拿到的都是最新那版，不需要改客户端。
3. **公开仓库不需要认证**，设备端不用带任何 token。

单文件上限 2 GB，我们的产物几百 KB，完全不是问题。

## 清单（manifest）

版本信息和下载地址放在一个纯文本里，随 Release 一起上传，文件名固定为 `latest.txt`：

```
version=1.1.1
arm64-v8a.url=https://github.com/you/repo/releases/latest/download/nativetool-arm64-v8a
arm64-v8a.sha256=3f9c...（64 位十六进制）
```

用纯文本而不是 JSON，是因为 ELF 里解析 JSON 要额外依赖，`key=value` 用 `strstr` 就够，shell 里 `sed` 也能读。

## 发布一次新版本

```bash
# 1. 改 src/version.h 里的 NT_VERSION，例如 1.1.1
# 2. 打包（自动编译 + 算 sha256 + 生成清单）
GH_REPO=you/repo ./tools/make-release.sh
# 3. 上传（有 gh CLI 的话）
gh release create v1.1.1 dist/* --title 1.1.1 --notes "修了什么"
```

没有 `gh` 就在网页上 `releases/new`，把 `dist/` 下 4 个文件拖上去。注意 `latest.txt` 名字别改。

## 运行形态：本体就一个文件，且是密文

磁盘上只会出现三样东西，都在 `.nativetool/` 里：

```
/data/local/tmp/nativetool              引导器（唯一需要手动推的文件）
/data/local/tmp/.nativetool/state       本体：一个文件，密文 + 版本号
/data/local/tmp/.nativetool/notice.txt  公告缓存（纯文本）
/data/local/tmp/.nativetool/conf        设置（换过节点才有）
```

`state` 是自制的小容器，头部是文本、后面跟原始密文字节：

```
NTST1
payload.version=3.0.0
launcher.version=2.0.0
min.version=2.4.0
payload.len=11504

<11504 字节 AES-256-CBC 密文，前 16 字节是 IV>
```

这样做的原因：以前是 `nativetool-payload` + `payload.version` + `min.version` + `launcher.version`
四个散文件，删一个就打架；现在换版本、断网降级、强制更新都只动这一个文件，
原子性靠 `rename` 保证（先写 `state.tmp.<pid>`，再 rename）。

老版本升上来时，引导器会把散文件自动合并进 `state` 并删掉它们，只提示一行。

## 设备上更新

清单地址**默认编在程序里**（`build.sh` 的 `MANIFEST_URL`），设备上直接：

```bash
/data/local/tmp/nativetool update     # 或者进菜单按 2
```

想临时换源用环境变量，想永久换源进菜单按 4：

```bash
# 临时：把清单指到别处
NATIVETOOL_MANIFEST=https://某镜像/https://github.com/you/repo/releases/latest/download/latest.txt \
  /data/local/tmp/nativetool update

# 设备端纯 shell（Termux / 有 curl 的环境，不依赖内置 TLS）
NATIVETOOL_MANIFEST=https://... sh update.sh
```

`update --check` 只比对版本不下载，适合放进定时任务。

## 下载进度

下载本体/引导器时终端里画一行：百分比、已传/总量、平均速度、剩余秒数。

```
  62%     7.3/11.8 MB   1.84 MB/s  剩余  2s
```

- 只有在 **stdout 是终端** 时才画；重定向或管道里自动闭嘴上，不会污染日志
- 没有 `Content-Length`（chunked）时只显示已传字节数和速度
- 关掉：`nt_progress_enable(0)`，或程序外接管道即可

## 强制更新

仓库根目录 `policy.txt` 里的 `key=value` 会被并进 `latest.txt` 末尾，云端由此下发策略，
改文件提交即可，不用重新编译：

| 键 | 含义 |
| --- | --- |
| `min.version=2.4.0` | 本地本体版本低于它 → 必须更新成功才能运行，否则直接退出 |
| `force=1` | 只要清单里有更新的版本，本次必须更新成功，不允许继续跑旧版 |

引导器行为：

1. 启动先拉清单，读 `min.version` / `force`，和本地 `.nativetool/payload.version` 比
2. 命中强制条件 → **跳过本地缓存**，直接下载
3. 下载/解密失败 → 打印「强制更新失败，这个版本已被淘汰」并 `exit 1`，不会退回旧版
4. 成功 → 正常启动
5. `min.version` 会缓存在 `.nativetool/min.version`，**断网时也照样拦截**
   （否则拔网线就能绕过强制更新）

不强制时一切照旧：能连上就更新，连不上就用本地缓存。

## 公告系统

仓库根目录放一个 `notice.txt`，`tools/make-release.sh` 会把它一起放进 `dist/`，
CI 发版时随 Release 上传。设备上：

- **引导器启动时**从更新源取 `notice.txt` 打印一次（清单文件同目录），
  取不到就用上次的缓存 `.nativetool/notice.txt`；缓存也没有就跳过
- **本体菜单按 5** 随时再看一次
- 不想看：`NT_NO_NOTICE=1 nativetool`

改公告不需要重新编译，改 `notice.txt` → 提交 → 等 CI → 下次启动就是新内容。
公告纯文本，不支持颜色和格式，太长会被截断显示。

## 节点选择（带测速）

直连 `github.com` 在国内经常不通。引导器内置一张节点表，**正常启动时会自动测速并选最快的**；
想手动挑或者看实时延迟：

```bash
nativetool --nodes
```

```
  下载节点（当前：直连 GitHub）
  ──────────────────────────────
   1  直连 GitHub   ?ms
   2  gh-proxy      ?ms
   3  ghfast        ?ms
   4  ghproxy.net   ?ms
   5  gitmirror     ?ms
   6  ghproxy.cc    ?ms

   t  测速     0 或回车  返回
  选择:
```

- `?ms` 表示没测过；按 `t` 逐个做 **TCP 连接 + TLS 握手**测速，测过就变成 `45 ms` 这样的实数，不通显示「不通」
- 输入编号即切换，写进 `.nativetool/conf` 的 `mirror=`，下次启动生效
- 选 `1` 就是直连（把 mirror 清空）
- 测的是到节点握手的耗时，不等于下载速度，但足够区分「能通／不通／慢」
- 节点表编在程序里（`src/updater.c` 的 `g_nodes[]`），加节点改这张表重编即可

拿到前缀后，拼 URL 的方式就是简单相加：

```
https://gh-proxy.com/https://github.com/owner/repo/releases/latest/download/latest.txt
```

本机实测（2026-11，不开代理）：

| 前缀 | 清单 | 二进制 |
| --- | --- | --- |
| `https://gh-proxy.com/` | 200，1.4s | 200，582120 B，sha256 与清单一致 |
| `https://ghfast.top/` | 200，1.6s | 200，sha256 一致 |
| `https://ghproxy.net/` | 200，但 14s（慢） | 未测 |
| `hub.gitmirror.com` / `ghproxy.cc` / `gh.llkk.cc` / `ghp.ci` | 连不上 | — |

**安全代价必须说清楚**：走镜像时清单和二进制**都**从镜像来，镜像可以把两者一起改掉。
这时 sha256 只防传输损坏，不防镜像作恶 —— 等于自己验证自己。
信任实际落在镜像运营者身上，TLS 只能证明「你连的确实是 gh-proxy.com」。
要真正防住，得让清单留在可信源、只让二进制走镜像，这个程序目前没做双源。

## 更新过程做了什么

```
GET latest.txt  ──►  解析 version / <abi>.url / <abi>.sha256
                     │
        版本比当前新？ ─否─► 退出（不降级，--force 可强制）
                     │是
                     ▼
        GET <abi>.url  ──► 写到 <自身路径>.new.<pid>
                     │
        SHA-256 对得上？ ─否─► 删除临时文件，报错退出
                     │是
        前 20 字节是 ELF？e_machine 对得上 ABI？ ─否─► 删除
                     │是
        chmod 0755 ──► rename(tmp, 自身路径) ──► 完成
```

几个工程上的点：

- **为什么不是直接覆盖自己**：Linux 允许对正在运行的可执行文件 `rename()` 覆盖，但不允许 `open(O_WRONLY)` 写它（`ETXTBSY`）。
  所以先写同目录的临时文件，`fsync`，再 `rename()` 原子替换。当前进程继续用旧 inode，下次启动就是新版。
- **为什么要校验 ELF 头**：`releases/latest/download` 在发版过程中可能短暂返回一个旧文件或错误页；
  SHA-256 对不上就放弃，不会把自己写坏。`e_machine` 再兜一层 —— 防止把 arm64 包装到 armv7 设备上。
- **TLS 证书从哪来**：不内置根证书。运行时读 `/apex/com.android.conscrypt/cacerts`（Android 14+）
  或 `/system/etc/security/cacerts`（旧版），交给 mbedTLS。系统更新根证书时跟着生效。
- **为什么不用 `raw.githubusercontent.com` 放二进制**：它有约 5 分钟的 CDN 缓存，刚发的版本可能取到旧的；
  而且文件只适合走 Git，不适合当下载分发。仓库里只放清单或源码，二进制走 Release。

## 三条路线对比

| | 内置 TLS（A/B） | 设备脚本（C） | PC 端 adb push |
| --- | --- | --- | --- |
| 依赖 | 无，纯 ELF | 设备要有 curl/wget | 要有电脑 + 数据线 |
| 体积 | +560 KB | 0 | 0 |
| 适用 | 设备在远处、无人值守 | Termux / Magisk | 设备在手边 |
| 首次部署 | 仍需手动推一次 | 同左 | 同左 |

第一版永远要手动推一次（那时还没有更新器），这点没有捷径。

## 国内网络与私有仓库

- **换镜像怎么配**：进菜单按 4，或者写 `nativetool.conf`，见上面「国内网络：换镜像」。
  代价也已在那里写明：镜像能改你的包，清单和二进制同源时校验等于自己验证自己。
- **私有仓库不行**。Release 资源对私有仓库要走 `api.github.com` 带 token，那种链接不能直接放客户端。
  非要私有就用带签名 URL 的对象存储，或者干脆把 token 编进去——但那等于把 token 发给每个拿到二进制的人，不建议。
- **想防"仓库被黑"**：SHA-256 只能防传输损坏，防不了源头被改。要防这个得对二进制做签名
  （Ed25519 公钥编进 ELF，私钥留在本地签名），这是另一套工程，需要的话可以加。

# 运行限制（无 APK 场景）

1. **noexec 分区** — `/sdcard`、`/mnt/*` 不能执行。用 `/data/local/tmp`、Termux 的 `$PREFIX` 或 root 的 `/data/adb`。
2. **W^X（Android 10+，targetSdk ≥ 29）** — 普通应用私有目录里的文件不能 `execve`，返回 `EACCES`。
   所以"装个壳 app 拉起自己的 ELF"在新系统上不可行；只能靠 adb shell、Termux 或 root。
3. **必须 PIE** — Android 5.0 起 linker 拒绝非 PIE 可执行文件。
4. **ABI** — 32 位 ELF 在只保留 64 位 linker 的设备上直接 `cannot execute`。

ELF 没有签名概念，不安装、不注册，也就不受包管理器管理；删掉就是删掉，不会自己重启（除非你自己做了常驻）。

# 常见报错

| 现象 | 原因 | 解决 |
| --- | --- | --- |
| `Permission denied` | 没 chmod / 在 noexec 分区 | `chmod 755`，换 `/data/local/tmp` |
| `cannot execute: 32-bit ELF` | ABI 不匹配 | 用 `arm64-v8a` |
| `only position independent executables (PIE) are supported` | 非 PIE | 加 `-fPIE -pie` |
| `CANNOT LINK EXECUTABLE: library "libc.so" not found` | 动态版 + 异常环境 | `STATIC=1` 编静态版 |
| `update: 拉取清单失败` + `HTTP 404` | Release 还没发布，或文件名不对 | 确认 `latest.txt` 是 release asset，且不是 draft/pre-release |
| `SHA-256 校验失败` | 文件被截断 / 清单过期 | 重跑 `make-release.sh` 再发版 |
| `没读到系统 CA 证书` | 设备没有标准 CA 目录 | 用 `update.sh` + curl，或改用静态根证书 |

# 扩展

改 `src/main.c` 加子命令即可。要 `-llog` 打 logcat、要开 socket、要读 `/proc`，都是普通 Linux 编程。
需要第三方库时，用 NDK 给对应 ABI 编一份 `.a`/`.so`，静态版直接静态链接进去。
