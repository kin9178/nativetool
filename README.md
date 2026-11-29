# nativetool —— 安卓上的自更新 ELF

一个交叉编译出来的 Android 原生可执行文件（aarch64 ELF），**没有 APK、没有 Java、没有 Gradle、没有 Android Studio**。
它自己会测速、自己会更新、自己会去云上把本体拉下来跑。

```
下载 → 校验 → 覆盖 → 运行，全部在这一个 578 KB 的 ELF 里完成
```

---

## 一、它做什么

启动一次，按顺序做五件事：

| 步骤 | 做什么 | 失败会怎样 |
| --- | --- | --- |
| ① 测速 | 并发探测 4 个节点，显示每个的延迟 | 全不通就报错退出 |
| ② 选节点 | 终端里按 1-4 选，回车用最快的 | 非终端环境自动用最快的 |
| ③ 取清单 | 拉 `latest.txt`，看线上版本 | 报「取不到清单」并退出 |
| ④ 自更新 | 清单里的启动器版本比自己的新，就换掉自己再**立即重载** | 失败就打警告，先用当前版本跑 |
| ⑤ 取本体 | 本地 `.nativetool/payload` 的 sha256 与清单一致就直接跑，不一致就下载覆盖 | 下载失败就报错退出 |

本体之前会先打印**免责声明**（从 `notice.url` 拉一份小文本，拉不到就不显示）。

## 二、磁盘上有什么

只有一个文件：

```
/data/local/tmp/
├── nativetool              ← 你装的启动器（唯一需要手动放的东西）
└── .nativetool/
    └── payload             ← 本体，10 MB，每次核对 sha256 决定要不要换
```

没有配置文件、没有版本号文件、没有缓存目录。节点选择是一次性的，不落盘。

## 三、装到手机上

```bash
adb push build/arm64-v8a/nativetool /data/local/tmp/nativetool
adb shell chmod 755 /data/local/tmp/nativetool
adb shell -t /data/local/tmp/nativetool
```

Windows 上双击 `一键运行.bat` 也行，它会自己找 adb、自己推、自己进终端。

## 四、命令行

```
nativetool                 正常启动（测速 → 更新 → 运行）
nativetool --nodes         只测速，不下载
nativetool --node 3        直接指定第 3 个节点
nativetool --force         不管本地，重新下载本体
nativetool --offline       不联网，直接跑本地本体
nativetool --no-notice     不显示免责声明
nativetool --quiet         不画进度条
nativetool --version       版本号
nativetool -- 参数...      把后面的参数传给本体
```

## 五、怎么编

需要 Android NDK（r21+，这里用的是 NDK r30），不需要别的：

```bash
./build.sh                       # 默认 arm64-v8a
STATIC=1 ./build.sh              # 静态链接，不依赖设备 libc.so
MANIFEST_URL=https://... ./build.sh   # 换更新源
```

mbedTLS 在 `third_party/mbedtls`（3.6.2），按 ABI 缓存编译结果在 `build/obj/<abi>/`。
没有 `third_party/mbedtls` 时先跑 `tools/fetch-mbedtls.sh`。

## 六、怎么发版

```bash
GH_REPO=kin9178/nativetool TAG=v7.0.0 ./tools/make-release.sh
```

`dist/` 里会有四个文件，推到 GitHub Release：

| 文件 | 作用 |
| --- | --- |
| `nativetool-launcher-arm64-v8a` | 启动器（578 KB） |
| `paradise-loader` | 本体（10 MB，外部二进制，脚本只校验不修改） |
| `notice.txt` | 免责声明 |
| `latest.txt` | 清单，设备拉的就是它 |

清单长这样：

```ini
version=7.0.0
url.arm64-v8a=https://github.com/kin9178/nativetool/releases/latest/download/paradise-loader
sha256.arm64-v8a=d8ec3437...
launcher.version=4.0.0
launcher.url.arm64-v8a=https://github.com/kin9178/nativetool/releases/latest/download/nativetool-launcher-arm64-v8a
launcher.sha256.arm64-v8a=47a413f2...
notice.url=https://github.com/kin9178/nativetool/releases/latest/download/notice.txt
```

**改免责声明不需要重下 10 MB**：它单独一个 `notice.txt` 附件，`latest.txt` 里换个链接就生效。

## 七、代码结构

| 文件 | 职责 | 大致行数 |
| --- | --- | --- |
| `src/launcher.c` | 主流程：测速 → 清单 → 自更新 → 免责声明 → 本体 → exec | 430 |
| `src/net.c` | 传输层：TLS 连接、HTTP GET、重定向、chunked、下载到文件/内存 | 700 |
| `src/manifest.c` | 节点表、并发测速、清单 key=value 解析、URL 加前缀 | 190 |
| `src/ui.c` | 颜色、中文宽度、横线、框、节点表、单行进度条 | 260 |
| `src/util.c` | 版本比较、SHA-256、ELF 检查、原子写、memfd 执行 | 280 |

原则：`net.c` 不管界面，`ui.c` 不管网络，`launcher.c` 只做流程编排。

## 八、几个绕不开的限制

1. **必须能连上 GitHub**：程序自己带着 TLS 栈，直连 `github.com:443`，手机要么能直连，要么走节点前缀。
2. **PIE**：Android 5.0+ 只允许 PIE 可执行文件，构建脚本已默认 `-fPIE -pie`。
3. **目录必须可执行**：`/sdcard` 是 noexec，装到 `/data/local/tmp` 或 Termux 私有目录。
4. **Android 10+ 的 W^X**：应用私有目录的 execve 会被拒绝，这时启动器会自动改成 memfd 内存执行。
5. **只编了 arm64-v8a**：其它架构要自己加 `ABIS`。
6. 节点是第三方代理，可用性不由本项目保证；`sha256` 与下载同源时，等于自己验证自己。

## 九、故障对照

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `所有节点都不通` | 手机没网 / 没过 VPN | 开网络或 VPN，`--nodes` 再看 |
| 某个节点显示 `TLS -0x...` | 这个镜像的证书或链路有问题 | 换节点 |
| `取不到清单` | 节点失效 / 仓库没发版 | 换节点，或去 Release 看 `latest.txt` 在不在 |
| `本体下载失败` | 网络断了，或清单 sha256 与实际不符 | 重试；发版后核对 sha |
| `起不来：Permission denied` | 目录不允许执行 | 换到 `/data/local/tmp`；启动器已会自动试 memfd |
| `起不来：Exec format error` | 下到的不是 aarch64 ELF | 检查本体文件是不是被换成了别的架构 |
