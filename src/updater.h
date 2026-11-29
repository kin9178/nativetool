#ifndef NT_UPDATER_H
#define NT_UPDATER_H

#include <stddef.h>

/* 所有状态都放在这个隐藏目录里，不往别处写 */
#define NT_STATE_DIR ".nativetool"

/* 云模式 / 缓存模式 */
#define NT_MODE_CLOUD 0
#define NT_MODE_CACHE 1
#define NT_MODE_ENCRYPTED 2

/* nt_download_to_mem 的返回值 */
#define NT_DL_OK   0
#define NT_DL_NET  (-1)
#define NT_DL_SHA  (-2)
#define NT_DL_ELF  (-3)

/* 本次进程里是否真的把二进制替换掉了（1 = 换了，该重启） */
int nt_updated(void);

/* 处理 "update" 子命令：检查 / 下载 / 校验 / 原子替换自身 */
int cmd_update(int argc, char **argv);

/* 交互式切换更新源（直连 / 镜像），写入 nativetool.conf */
int cmd_source(void);

/* 让报错信息带上程序名 */
void updater_set_prog(const char *name);

/* 下载进度：0 关掉（默认开，非终端自动不画） */
void nt_progress_enable(int on);

/* ---- 给引导器（launcher.c）用的底层接口 ---- */

/* 版本号比较：a>b 返回 1，相等 0，a<b 返回 -1 */
int nt_cmp_version(const char *a, const char *b);

/* 从清单文本里取 key=value，成功返回 0 */
int nt_manifest_get(const char *text, const char *key, char *out, size_t cap);

/* 取一个 URL 的正文，返回 malloc 的字符串（调用方 free），失败 NULL */
char *nt_fetch_text(const char *url);

/* 取公告（清单同目录的 notice.txt），用完 free() */
char *nt_fetch_notice(void);

/* 下载 + 校验 sha256 + 校验 ELF + 写文件，成功返回 0 */
int nt_download_verify(const char *url, const char *dest, const char *expect_sha);

/* 生效的清单地址（环境变量 > 配置文件 > 编译内置），没有则 NULL */
const char *nt_manifest_url(void);

/* 按配置的镜像前缀改写下载地址 */
void nt_apply_mirror(char *url, size_t n);

/* 交互式节点选择（直连 / 各镜像 + 测速），返回 0 表示正常 */
int nt_cmd_nodes(void);

/* 并发测速所有节点，自动选最快的写进配置；0 = 选到了 */
int nt_autoselect_node(void);

/* 下载到内存并校验 sha256 + ELF 头（云模式用） */
int nt_download_to_mem(const char *url, const char *expect_sha,
                       unsigned char **out, size_t *outlen);

/* 解密密文本体（AES-256-CBC，前 16 字节 IV），成功返回 0，*out 由调用方 free */
int nt_decrypt_payload(const unsigned char *in, size_t inlen,
                       unsigned char **out, size_t *outlen);

/* 下载 + 校验 sha256（不校验 ELF，用于密文本体） */
int nt_download_verify_raw(const char *url, const char *dest, const char *expect_sha);

/* 当前模式：NT_MODE_CLOUD / NT_MODE_CACHE */
int nt_conf_mode(void);

/* 关掉配置文件读写（引导器把所有状态都放进自己的单文件包里） */
void nt_conf_persist_enable(int on);

/* 当前生效的镜像前缀（没有则空串） */
const char *nt_mirror_get(void);

/* 一块内存的 sha256，输出 64 位小写十六进制（out 至少 65 字节） */
void nt_sha256_hex(const unsigned char *p, size_t n, char out[65]);

/* 取自身路径（/proc/self/exe），成功返回 0 */
int nt_self_path(char *buf, size_t n);

#endif /* NT_UPDATER_H */
