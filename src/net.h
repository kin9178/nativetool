/*
 * net.h —— 传输层：HTTPS GET（内置 mbedTLS）
 *
 * 只管“把字节拿回来”，不管拿来做什么。进度刷新交给 ui 层。
 */
#ifndef NT_NET_H
#define NT_NET_H

#include <stddef.h>

typedef int (*nt_sink_fn)(void *ctx, const void *data, size_t len);

/* 失败类型，供上层给不同提示 */
enum {
    NT_ERR_NONE = 0,
    NT_ERR_TCP  = 1,   /* 连不上（DNS/防火墙/网络不通） */
    NT_ERR_TLS  = 2,   /* TCP 通了但握手失败（证书/中间人/节点坏） */
};

void nt_net_set_prog(const char *name);
void nt_net_set_quiet(int on);      /* 测速时不打印报错 */
int  nt_net_last_error(void);       /* 上一次失败的 NT_ERR_* */
int  nt_net_last_code(void);        /* 上一次 TLS 错误码 */

/* GET 并流式交给 sink；跟随重定向，支持 chunked */
int nt_http_get(const char *url, nt_sink_fn sink, void *ctx);

/* GET 成以 \0 结尾的字符串（malloc，调用方 free），失败返回 NULL */
char *nt_fetch_text(const char *url);

/* 探测 host:port 的 TCP+TLS 握手耗时(ms)，失败返回 -1 并设置错误类型 */
int nt_probe_host(const char *host, const char *port, int *kind, int *err);

/* 下载到文件：先写 dest，校验成功才保留；返回 0 / -1 */
int nt_download_file(const char *url, const char *dest, const char *expect_sha,
                     int want_elf);

/* 下载到内存（本体直接 exec 用）：返回 0 / NT_ERR_* */
int nt_download_mem(const char *url, const char *expect_sha,
                    unsigned char **out, size_t *outlen);

/* 画不画进度条（管道/重定向时自动关） */
void nt_net_progress(int on);

#endif /* NT_NET_H */
