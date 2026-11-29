/*
 * manifest.c —— 节点表、测速、清单解析
 */
#define _GNU_SOURCE

#include "manifest.h"
#include "net.h"
#include "version.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const nt_node_t g_nodes[] = {
    { "直连 GitHub",  "" },
    { "gh-proxy",     "https://gh-proxy.com/" },
    { "ghfast",       "https://ghfast.top/" },
    { "ghproxy.net",  "https://ghproxy.net/" },
};

int nt_node_count(void)
{
    return (int)(sizeof g_nodes / sizeof g_nodes[0]);
}

const nt_node_t *nt_node_at(int i)
{
    if (i < 0 || i >= nt_node_count())
        return NULL;
    return &g_nodes[i];
}

int nt_node_default(void)
{
    return 0;
}

int nt_node_match(const char *prefix)
{
    if (!prefix)
        return -1;
    for (int i = 0; i < nt_node_count(); i++) {
        if (!strcmp(g_nodes[i].prefix, prefix))
            return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* 测速                                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    int idx;
    int ms;
    int kind;
    int err;
} probe_t;

static void *probe_one(void *arg)
{
    probe_t *p = arg;
    const nt_node_t *n = &g_nodes[p->idx];

    /* 前缀本身没有 host（直连），就探 github.com */
    char host[256] = "github.com";
    char port[8] = "443";

    if (n->prefix[0]) {
        const char *h = n->prefix + 8;   /* 跳过 https:// */
        const char *slash = strchr(h, '/');
        size_t len = slash ? (size_t)(slash - h) : strlen(h);
        if (len >= sizeof host)
            len = sizeof host - 1;
        memcpy(host, h, len);
        host[len] = '\0';
    }

    nt_net_set_quiet(1);
    p->ms = nt_probe_host(host, port, &p->kind, &p->err);
    nt_net_set_quiet(0);
    return NULL;
}

void nt_nodes_probe(int *ms, int *kind, int *err)
{
    int n = nt_node_count();
    probe_t pr[8];
    pthread_t th[8];

    for (int i = 0; i < n; i++) {
        pr[i].idx = i;
        pr[i].ms = -2;
        pr[i].kind = 0;
        pr[i].err = 0;
        if (pthread_create(&th[i], NULL, probe_one, &pr[i]) != 0)
            pr[i].ms = -1;
        else
            pthread_detach(th[i]);
    }

    /* 最多等 4 秒 */
    for (int t = 0; t < 40; t++) {
        int done = 1;
        for (int i = 0; i < n; i++) {
            if (pr[i].ms == -2)
                done = 0;
        }
        if (done)
            break;
        usleep(100000);
    }

    for (int i = 0; i < n; i++) {
        ms[i] = pr[i].ms == -2 ? -1 : pr[i].ms;
        kind[i] = pr[i].kind;
        err[i] = pr[i].err;
    }
}

/* ------------------------------------------------------------------ */
/* 前缀                                                                */
/* ------------------------------------------------------------------ */

void nt_url_with_node(char *url, size_t cap, int node)
{
    const nt_node_t *n = nt_node_at(node);
    if (!n || !n->prefix[0] || !url[0])
        return;

    /* 已经带前缀了就别套第二层 */
    if (!strncmp(url, n->prefix, strlen(n->prefix)))
        return;
    for (int i = 0; i < nt_node_count(); i++) {
        size_t pl = strlen(g_nodes[i].prefix);
        if (pl && !strncmp(url, g_nodes[i].prefix, pl))
            return;
    }

    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s%s", n->prefix, url);
    snprintf(url, cap, "%s", tmp);
}

/* ------------------------------------------------------------------ */
/* 清单                                                                */
/* ------------------------------------------------------------------ */

const char *nt_manifest_default(void)
{
    return NT_MANIFEST_URL;
}

int nt_manifest_parse(const char *text, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    const char *p = text;

    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        if (len > klen && !strncmp(p, key, klen) && p[klen] == '=') {
            size_t vlen = len - klen - 1;
            if (vlen >= cap)
                vlen = cap - 1;
            memcpy(out, p + klen + 1, vlen);
            while (vlen > 0 && (out[vlen - 1] == '\r' || out[vlen - 1] == '\n' ||
                                out[vlen - 1] == ' ' || out[vlen - 1] == '\t'))
                vlen--;
            out[vlen] = '\0';
            return vlen > 0 ? 0 : -1;
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return -1;
}
