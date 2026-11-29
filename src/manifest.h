/*
 * manifest.h —— 下载节点与清单解析
 *
 * 节点 = 一个能代理 GitHub 下载的地址前缀；直连的前缀是空串。
 * 清单 = 纯文本 key=value，一行一个。
 */
#ifndef NT_MANIFEST_H
#define NT_MANIFEST_H

#include <stddef.h>

typedef struct {
    const char *name;
    const char *prefix;   /* 空串 = 直连 github.com */
} nt_node_t;

int         nt_node_count(void);
const nt_node_t *nt_node_at(int i);
int         nt_node_default(void);                  /* 直连 */
int         nt_node_match(const char *prefix);      /* 找不到返回 -1 */

/* 并发测速，结果写进 ms/kind/err（长度 = nt_node_count()） */
void nt_nodes_probe(int *ms, int *kind, int *err);

/* 给清单里的 github 链接套上节点前缀（已经带前缀就不动） */
void nt_url_with_node(char *url, size_t cap, int node);

/* 从清单文本里取 key 的值；找不到返回 -1 */
int nt_manifest_parse(const char *text, const char *key, char *out, size_t cap);

/* 编进程序里的默认清单地址 */
const char *nt_manifest_default(void);

#endif /* NT_MANIFEST_H */
