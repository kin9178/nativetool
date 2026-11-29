/*
 * updater.c —— 纯 C 的 HTTPS 自更新
 *
 * 不依赖 curl / wget / APK / Java：内置 mbedTLS，直接对 GitHub 发起 HTTPS 请求。
 * 证书信任链从 Android 系统的 /system/etc/security/cacerts 读取。
 *
 * 清单格式（纯文本，一行一个 key=value）：
 *
 *   version=1.1.0
 *   arm64-v8a.url=https://github.com/owner/repo/releases/download/v1.1.0/nativetool-arm64-v8a
 *   arm64-v8a.sha256=<64 位十六进制>
 *   ...（每个 ABI 一组）
 *
 * 更新流程：取清单 → 比版本 → 下载到 <自身>.new.<pid> → 校验 SHA-256 与
 * ELF 机器类型 → chmod 0755 → rename() 原子覆盖自身。
 */
#define _GNU_SOURCE

#include "updater.h"
#include "ui.h"
#include "version.h"

#define PAYLOAD_MAX (64u << 20)

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/aes.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#ifndef NT_MANIFEST_URL
#define NT_MANIFEST_URL ""
#endif

#define MAX_REDIRECT 5
#define MANIFEST_MAX (256 * 1024)

static const char *g_prog = "nativetool";

void updater_set_prog(const char *name)
{
    if (name && *name)
        g_prog = name;
}

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static int g_quiet;

static int g_last_tls_err;

static void tls_error(const char *what, int ret)
{
    char msg[256];

    g_last_tls_err = ret;
    if (g_quiet)
        return;
    mbedtls_strerror(ret, msg, sizeof msg);
    fprintf(stderr, "%s: %s: %s (-0x%04x)\n", g_prog, what, msg, (unsigned)-ret);
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = '\0';
    return s;
}

static int parse_url(const char *url, char *host, size_t hcap,
                     char *port, size_t pcap, char *path, size_t pathcap)
{
    if (strncmp(url, "https://", 8) != 0) {
        fprintf(stderr, "%s: 只支持 https:// 地址: %s\n", g_prog, url);
        return -1;
    }
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    const char *hostend = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(hostend - p));

    size_t hlen = colon ? (size_t)(colon - p) : (size_t)(hostend - p);
    if (hlen == 0 || hlen >= hcap)
        return -1;
    memcpy(host, p, hlen);
    host[hlen] = '\0';

    if (colon) {
        size_t plen = (size_t)(hostend - colon - 1);
        if (plen == 0 || plen >= pcap)
            return -1;
        memcpy(port, colon + 1, plen);
        port[plen] = '\0';
    } else {
        snprintf(port, pcap, "443");
    }

    snprintf(path, pathcap, "%s", slash ? slash : "/");
    return 0;
}

/* 把 Location 解析成绝对地址 */
static void resolve_url(const char *base, const char *loc, char *out, size_t cap)
{
    if (!strncmp(loc, "https://", 8) || !strncmp(loc, "http://", 7)) {
        snprintf(out, cap, "%s", loc);
        return;
    }

    const char *p = base + 8;
    const char *slash = strchr(p, '/');
    size_t origin_len = slash ? (size_t)(slash - base) : strlen(base);

    if (loc[0] == '/') {
        snprintf(out, cap, "%.*s%s", (int)origin_len, base, loc);
        return;
    }

    /* 相对路径：取 base 所在目录 */
    if (slash) {
        const char *last = strrchr(slash, '/');
        if (last) {
            snprintf(out, cap, "%.*s/%s", (int)(last - base), base, loc);
            return;
        }
    }
    snprintf(out, cap, "%.*s/%s", (int)origin_len, base, loc);
}

static int cmp_version(const char *a, const char *b)
{
    while (*a || *b) {
        char *ea = NULL, *eb = NULL;
        long va = strtol(a, &ea, 10);
        long vb = strtol(b, &eb, 10);

        if (va != vb)
            return va < vb ? -1 : 1;

        a = (ea && *ea == '.') ? ea + 1 : (ea ? ea : a + strlen(a));
        b = (eb && *eb == '.') ? eb + 1 : (eb ? eb : b + strlen(b));

        if (!*a && !*b)
            break;
        if (!*a || !*b)
            return *a ? 1 : -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 连接：TCP + TLS，CA 来自系统                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cacert;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    unsigned char buf[8192];
    size_t pos, len;
    int eof;
    int inited;
} conn_t;

static int load_system_cas(mbedtls_x509_crt *chain)
{
    static const char *const dirs[] = {
        "/apex/com.android.conscrypt/cacerts", /* Android 14+ */
        "/system/etc/security/cacerts",        /* 旧版本 */
    };
    int loaded = 0;
    char path[512];

    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        DIR *d = opendir(dirs[i]);
        if (!d)
            continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.')
                continue;
            snprintf(path, sizeof path, "%s/%s", dirs[i], e->d_name);
            if (mbedtls_x509_crt_parse_file(chain, path) == 0)
                loaded++;
        }
        closedir(d);
    }
    return loaded;
}

static void conn_close(conn_t *c)
{
    if (!c->inited)
        return;
    mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_net_free(&c->net);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_x509_crt_free(&c->cacert);
    mbedtls_ctr_drbg_free(&c->ctr_drbg);
    mbedtls_entropy_free(&c->entropy);
    c->inited = 0;
}

static int conn_open(conn_t *c, const char *host, const char *port)
{
    int ret;

    memset(c, 0, sizeof *c);
    mbedtls_net_init(&c->net);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->cacert);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->ctr_drbg);
    c->inited = 1;

    ret = mbedtls_ctr_drbg_seed(&c->ctr_drbg, mbedtls_entropy_func, &c->entropy,
                                (const unsigned char *)"nativetool-update", 17);
    if (ret != 0) {
        tls_error("ctr_drbg_seed", ret);
        goto fail;
    }

    ret = mbedtls_net_connect(&c->net, host, port, MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) {
        if (!g_quiet) {
            fprintf(stderr, "%s: 连不上 %s:%s（mbedtls -0x%04x）\n",
                    g_prog, host, port, (unsigned)-ret);
            fprintf(stderr, "  这个程序直连 GitHub，手机必须能访问 github.com。\n");
        }
        goto fail;
    }

    {
        /* 不设超时的话，TCP 连上但对方不回包时会一直阻塞，看着像死机。 */
        struct timeval tv = { 10, 0 };
        setsockopt(c->net.fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
        setsockopt(c->net.fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);
    }

    ret = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        tls_error("ssl_config_defaults", ret);
        goto fail;
    }

    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->ctr_drbg);
    mbedtls_ssl_conf_read_timeout(&c->conf, 15000);

    int cas = load_system_cas(&c->cacert);
    if (cas == 0) {
        fprintf(stderr, "%s: 没读到系统 CA 证书，无法校验证书\n", g_prog);
        goto fail;
    }
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->cacert, NULL);

    ret = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (ret != 0) {
        tls_error("ssl_setup", ret);
        goto fail;
    }
    mbedtls_ssl_set_hostname(&c->ssl, host);
    mbedtls_ssl_set_bio(&c->ssl, &c->net, mbedtls_net_send, mbedtls_net_recv, NULL);

    while ((ret = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            tls_error("TLS 握手失败", ret);
            goto fail;
        }
    }
    return 0;

fail:
    conn_close(c);
    return -1;
}

static ssize_t br_fill(conn_t *c)
{
    int ret;
    do {
        ret = mbedtls_ssl_read(&c->ssl, c->buf, sizeof c->buf);
    } while (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE);

    if (ret <= 0) {
        c->eof = 1;
        return -1;
    }
    c->pos = 0;
    c->len = (size_t)ret;
    return ret;
}

static int br_getc(conn_t *c)
{
    if (c->pos >= c->len && br_fill(c) < 0)
        return -1;
    return c->buf[c->pos++];
}

static ssize_t br_read(conn_t *c, unsigned char *out, size_t n)
{
    size_t got = 0;
    while (got < n) {
        if (c->pos >= c->len && br_fill(c) < 0)
            break;
        size_t avail = c->len - c->pos;
        size_t take = (n - got) < avail ? (n - got) : avail;
        memcpy(out + got, c->buf + c->pos, take);
        c->pos += take;
        got += take;
    }
    return (ssize_t)got;
}

static int br_readline(conn_t *c, char *line, size_t cap)
{
    size_t i = 0;
    int ch;
    while ((ch = br_getc(c)) >= 0) {
        if (ch == '\n') {
            if (i > 0 && line[i - 1] == '\r')
                i--;
            line[i] = '\0';
            return 0;
        }
        if (i + 1 < cap)
            line[i++] = (char)ch;
    }
    line[i] = '\0';
    return i > 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* HTTP                                                                */
/* ------------------------------------------------------------------ */

typedef int (*sink_fn)(void *ctx, const void *data, size_t len);

static int read_chunked(conn_t *c, sink_fn sink, void *ctx)
{
    unsigned char buf[8192];
    char line[128];

    for (;;) {
        if (br_readline(c, line, sizeof line) != 0)
            return -1;
        char *semi = strchr(line, ';');
        if (semi)
            *semi = '\0';
        char *s = trim(line);
        if (!*s)
            continue;

        unsigned long n = strtoul(s, NULL, 16);
        if (n == 0) {
            /* 吃掉 trailer 直到空行 */
            while (br_readline(c, line, sizeof line) == 0 && line[0])
                ;
            return 0;
        }
        while (n > 0) {
            size_t take = n < sizeof buf ? (size_t)n : sizeof buf;
            ssize_t got = br_read(c, buf, take);
            if (got <= 0)
                return -1;
            if (sink(ctx, buf, (size_t)got) != 0)
                return -1;
            n -= (unsigned long)got;
        }
        br_readline(c, line, sizeof line); /* chunk 末尾的 CRLF */
    }
}

/* ------------------------------------------------------------------ */
/* 下载进度（终端里画一行，管道/重定向时自动闭嘴）                        */
/* ------------------------------------------------------------------ */

static int g_progress = 1;   /* nt_progress_enable(0) 关掉 */
static int g_dl_want;        /* 上层这次传输要不要看进度 */
static int g_dl_draw;        /* 真的在画吗（tty 才画） */
static size_t g_dl_got, g_dl_total;
static double g_dl_t0, g_dl_last;

static double now_sec(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void nt_progress_enable(int on)
{
    g_progress = on;
}

static void dl_begin(size_t total)
{
    g_dl_got = 0;
    g_dl_total = total;
    g_dl_t0 = g_dl_last = now_sec();
    g_dl_draw = g_progress && isatty(STDOUT_FILENO);
}

static int term_cols(void)
{
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40)
        return (int)ws.ws_col;
    return 80;
}

/* 只在同一行重画：先 \r 回行首，再 \033[K 清掉本行残留 */
static void dl_show(void)
{
    double t  = now_sec();
    double el = t - g_dl_t0;
    double mb = (double)g_dl_got / 1048576.0;
    double sp = el > 0.05 ? mb / el : 0.0;
    int cols = term_cols();
    char line[256];

    if (g_dl_total > 0) {
        int pct = (int)(g_dl_got * 100 / g_dl_total);
        double left = (double)(g_dl_total - g_dl_got) / 1048576.0;
        int eta = sp > 0.005 ? (int)(left / sp + 0.5) : -1;
        double total_mb = (double)g_dl_total / 1048576.0;
        int cells = cols - 54;

        if (pct > 100)
            pct = 100;
        if (cells < 8)
            cells = 8;
        if (cells > 26)
            cells = 26;

        char bar[32];
        int fill = pct * cells / 100;
        for (int i = 0; i < cells; i++)
            bar[i] = i < fill ? '#' : '-';
        bar[cells] = '\0';

        if (eta >= 0)
            snprintf(line, sizeof line,
                     "  [%s]%3d%%  %5.1f / %5.1f MB  %5.2f MB/s  剩 %2ds",
                     bar, pct, mb, total_mb, sp, eta);
        else
            snprintf(line, sizeof line,
                     "  [%s]%3d%%  %5.1f / %5.1f MB  %5.2f MB/s",
                     bar, pct, mb, total_mb, sp);
    } else {
        snprintf(line, sizeof line, "  已下载 %5.1f MB   %5.2f MB/s", mb, sp);
    }

    if (ui_color())
        printf("\r%s\033[K", line);
    else
        printf("\r%-*s", cols > 1 ? cols - 1 : 60, line);
    fflush(stdout);
}

static void dl_tick(size_t got)
{
    if (!g_dl_draw)
        return;

    g_dl_got += got;

    double t = now_sec();
    int done = g_dl_total > 0 && g_dl_got >= g_dl_total;

    if (!done && t - g_dl_last < 0.15)
        return;
    g_dl_last = t;
    dl_show();
}

/* 结束后把这一行擦干净，让后面的“已更新”从同一行位置接着打 */
static void dl_end(void)
{
    if (!g_dl_draw)
        return;

    if (ui_color()) {
        printf("\r\033[K");
    } else {
        int cols = term_cols();
        printf("\r%-*s\r", cols > 1 ? cols - 1 : 60, "");
    }
    fflush(stdout);
    g_dl_draw = 0;
}

static int http_fetch(const char *url, sink_fn sink, void *ctx, int depth)
{
    if (depth > MAX_REDIRECT) {
        fprintf(stderr, "%s: 重定向次数过多\n", g_prog);
        return -1;
    }

    char host[256], port[8], path[1024];
    if (parse_url(url, host, sizeof host, port, sizeof port, path, sizeof path) != 0)
        return -1;

    conn_t c;
    if (conn_open(&c, host, port) != 0)
        return -1;

    char req[1600];
    int n = snprintf(req, sizeof req,
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: nativetool/%s\r\n"
                     "Accept: */*\r\n"
                     "Connection: close\r\n\r\n",
                     path, host, NT_VERSION);
    size_t off = 0, total = (size_t)n;
    while (off < total) {
        int w = mbedtls_ssl_write(&c.ssl, (const unsigned char *)req + off, total - off);
        if (w == MBEDTLS_ERR_SSL_WANT_READ || w == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (w <= 0) {
            fprintf(stderr, "%s: 发送请求失败\n", g_prog);
            conn_close(&c);
            return -1;
        }
        off += (size_t)w;
    }

    char line[1024];
    if (br_readline(&c, line, sizeof line) != 0) {
        fprintf(stderr, "%s: 无 HTTP 响应\n", g_prog);
        conn_close(&c);
        return -1;
    }

    int code = 0;
    if (sscanf(line, "HTTP/%*d.%*d %d", &code) != 1) {
        fprintf(stderr, "%s: 响应格式异常: %s\n", g_prog, line);
        conn_close(&c);
        return -1;
    }

    long clen = -1;
    int chunked = 0;
    char location[1024] = { 0 };

    while (br_readline(&c, line, sizeof line) == 0 && line[0]) {
        if (!strncasecmp(line, "Content-Length:", 15)) {
            clen = strtol(line + 15, NULL, 10);
        } else if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
            if (strcasestr(line, "chunked"))
                chunked = 1;
        } else if (!strncasecmp(line, "Location:", 9)) {
            snprintf(location, sizeof location, "%s", trim(line + 9));
        }
    }

    if (code >= 300 && code < 400 && location[0]) {
        char next[2048];
        resolve_url(url, location, next, sizeof next);
        conn_close(&c);
        return http_fetch(next, sink, ctx, depth + 1);
    }

    if (code != 200) {
        fprintf(stderr, "%s: HTTP %d: %s\n", g_prog, code, url);
        conn_close(&c);
        return -1;
    }

    if (g_dl_want)
        dl_begin(chunked || clen <= 0 ? 0 : (size_t)clen);

    int rc = 0;
    if (chunked) {
        rc = read_chunked(&c, sink, ctx);
    } else if (clen >= 0) {
        unsigned char buf[8192];
        long left = clen;
        while (left > 0) {
            size_t take = (size_t)left < sizeof buf ? (size_t)left : sizeof buf;
            ssize_t got = br_read(&c, buf, take);
            if (got <= 0) {
                rc = -1;
                break;
            }
            if (sink(ctx, buf, (size_t)got) != 0) {
                rc = -1;
                break;
            }
            if (g_dl_want)
                dl_tick((size_t)got);
            left -= got;
        }
    } else {
        unsigned char buf[8192];
        ssize_t got;
        while ((got = br_read(&c, buf, sizeof buf)) > 0) {
            if (sink(ctx, buf, (size_t)got) != 0) {
                rc = -1;
                break;
            }
            if (g_dl_want)
                dl_tick((size_t)got);
        }
    }

    if (rc != 0)
        fprintf(stderr, "%s: 下载中断: %s\n", g_prog, url);
    conn_close(&c);
    return rc;
}

/* ------------------------------------------------------------------ */
/* 内存 sink / 文件 sink                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len, cap;
} membuf_t;

static int mem_sink(void *ctx, const void *data, size_t len)
{
    membuf_t *m = ctx;
    if (m->len + len + 1 > MANIFEST_MAX)
        return -1;
    if (m->len + len + 1 > m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 4096;
        while (ncap < m->len + len + 1)
            ncap *= 2;
        char *np = realloc(m->data, ncap);
        if (!np)
            return -1;
        m->data = np;
        m->cap = ncap;
    }
    memcpy(m->data + m->len, data, len);
    m->len += len;
    m->data[m->len] = '\0';
    return 0;
}

typedef struct {
    int fd;
    mbedtls_sha256_context sha;
} file_sink_t;

static int file_sink(void *ctx, const void *data, size_t len)
{
    file_sink_t *f = ctx;
    mbedtls_sha256_update(&f->sha, (const unsigned char *)data, len);

    const unsigned char *p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t w = write(f->fd, p, left);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        left -= (size_t)w;
    }
    return 0;
}

/* ---- 下载到内存（云模式）：既进缓冲区也算 sha256 ---- */

typedef struct {
    unsigned char *data;
    size_t len, cap;
    mbedtls_sha256_context sha;
} blob_t;

static int blob_sink(void *ctx, const void *data, size_t len)
{
    blob_t *b = ctx;

    if (b->len + len > PAYLOAD_MAX)
        return -1;
    if (b->len + len > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 65536;
        while (ncap < b->len + len)
            ncap *= 2;
        unsigned char *np = realloc(b->data, ncap);
        if (!np)
            return -1;
        b->data = np;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    mbedtls_sha256_update(&b->sha, (const unsigned char *)data, len);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 清单解析                                                            */
/* ------------------------------------------------------------------ */

static int manifest_get(const char *text, const char *key, char *out, size_t cap)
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
            /* 兼容 CRLF 和行尾空格 */
            while (vlen > 0 && (out[vlen - 1] == '\r' || out[vlen - 1] == '\n' ||
                                out[vlen - 1] == ' ' || out[vlen - 1] == '\t'))
                vlen--;
            out[vlen] = '\0';
            return 0;
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* 下载 + 校验 + 替换                                                        */
/* ------------------------------------------------------------------ */

static int check_elf(const char *path)
{
    unsigned char h[20];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, h, sizeof h);
    close(fd);
    if (n < 20)
        return -1;
    if (memcmp(h, "\x7f" "ELF", 4) != 0) {
        fprintf(stderr, "%s: 下载内容不是 ELF\n", g_prog);
        return -1;
    }
    /* e_machine 在偏移 18，小端 */
    unsigned machine = (unsigned)h[18] | ((unsigned)h[19] << 8);
    static const struct { const char *abi; unsigned machine; } map[] = {
        { "arm64-v8a", 183 }, { "armeabi-v7a", 40 }, { "x86_64", 62 },
        { "x86", 3 }, { "riscv64", 243 },
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (!strcmp(map[i].abi, NT_ABI)) {
            if (machine != map[i].machine) {
                fprintf(stderr, "%s: ELF 架构不匹配（期望 %s, machine=%u）\n",
                        g_prog, NT_ABI, machine);
                return -1;
            }
            return 0;
        }
    }
    return 0;
}

static void hex_digest(const unsigned char *d, char *out)
{
    static const char *hx = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hx[d[i] >> 4];
        out[i * 2 + 1] = hx[d[i] & 0xf];
    }
    out[64] = '\0';
}

static int download_verify_ex(const char *url, const char *dest, const char *expect_sha, int want_elf)
{
    file_sink_t f;
    f.fd = open(dest, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (f.fd < 0) {
        fprintf(stderr, "%s: 无法写入 %s: %s\n", g_prog, dest, strerror(errno));
        return -1;
    }

    mbedtls_sha256_init(&f.sha);
    mbedtls_sha256_starts(&f.sha, 0);

    g_dl_want = 1;
    int rc = http_fetch(url, file_sink, &f, 0);
    g_dl_want = 0;
    dl_end();

    unsigned char digest[32];
    char hex[65];
    mbedtls_sha256_finish(&f.sha, digest);
    mbedtls_sha256_free(&f.sha);

    if (fsync(f.fd) != 0)
        rc = -1;
    if (close(f.fd) != 0)
        rc = -1;

    if (rc != 0) {
        unlink(dest);
        return -1;
    }

    hex_digest(digest, hex);
    if (expect_sha && *expect_sha) {
        char want[65];
        snprintf(want, sizeof want, "%s", expect_sha);
        for (char *q = want; *q; q++)
            *q = (char)((*q >= 'A' && *q <= 'F') ? *q - 'A' + 'a' : *q);

        if (strcmp(hex, want) != 0) {
            fprintf(stderr, "%s: SHA-256 校验失败\n  期望 %s\n  实际 %s\n",
                    g_prog, want, hex);
            unlink(dest);
            return -1;
        }
    } else {
        printf("   sha256  %s (清单未提供，未校验)\n", hex);
    }

    if (want_elf && check_elf(dest) != 0) {
        unlink(dest);
        return -1;
    }
    return 0;
}

/* ---- 下载到内存：云模式用，不留文件 ---- */

int nt_download_to_mem(const char *url, const char *expect_sha,
                       unsigned char **out, size_t *outlen)
{
    blob_t b;

    memset(&b, 0, sizeof b);

    mbedtls_sha256_init(&b.sha);
    mbedtls_sha256_starts(&b.sha, 0);

    g_dl_want = 1;
    int rc = http_fetch(url, blob_sink, &b, 0);
    g_dl_want = 0;
    dl_end();

    unsigned char digest[32];
    char hex[65];
    mbedtls_sha256_finish(&b.sha, digest);
    mbedtls_sha256_free(&b.sha);

    if (rc != 0 || !b.data) {
        free(b.data);
        return NT_DL_NET;
    }

    hex_digest(digest, hex);

    if (expect_sha && *expect_sha) {
        char want[65];
        snprintf(want, sizeof want, "%s", expect_sha);
        for (char *q = want; *q; q++)
            *q = (char)((*q >= 'A' && *q <= 'F') ? *q - 'A' + 'a' : *q);

        if (strcmp(hex, want) != 0) {
            fprintf(stderr, "%s: SHA-256 校验失败（下载内容不完整或被篡改）\n", g_prog);
            free(b.data);
            return NT_DL_SHA;
        }
    }

    *out    = b.data;
    *outlen = b.len;
    return NT_DL_OK;
}

/* ------------------------------------------------------------------ */
/* 命令入口                                                             */
/* ------------------------------------------------------------------ */

/* ---- 更新源配置：<程序所在目录>/nativetool.conf ---- */

static char g_mirror[512];
static char g_conf_manifest[1200];
static int  g_conf_loaded;
static int  g_conf_mode = NT_MODE_CLOUD;

static ssize_t self_path(char *buf, size_t n)
{
    ssize_t r = readlink("/proc/self/exe", buf, n - 1);
    if (r <= 0)
        return -1;
    buf[r] = '\0';
    return r;
}

static int self_dir(char *buf, size_t n)
{
    char self[1024];

    if (self_path(self, sizeof self) < 0)
        return -1;

    char *slash = strrchr(self, '/');
    if (!slash)
        return -1;
    *slash = '\0';

    snprintf(buf, n, "%s", self);
    return 0;
}

/* 所有状态只放在一个隐藏目录里：<程序目录>/.nativetool/ */
static int state_dir(char *buf, size_t n)
{
    char dir[1024];

    if (self_dir(dir, sizeof dir) != 0)
        return -1;

    snprintf(buf, n, "%s/" NT_STATE_DIR, dir);
    return 0;
}

static int mkdir_p(const char *path)
{
    char tmp[1200];

    snprintf(tmp, sizeof tmp, "%s", path);

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/* 读配置：优先 <程序目录>/.nativetool/conf，兼容旧的 nativetool.conf */
static int conf_read_path(char *buf, size_t n)
{
    char state[1200];

    if (state_dir(state, sizeof state) == 0) {
        snprintf(buf, n, "%s/conf", state);
        if (access(buf, R_OK) == 0)
            return 0;
    }

    char dir[1024];
    if (self_dir(dir, sizeof dir) == 0) {
        snprintf(buf, n, "%s/" NT_STATE_DIR "/conf", dir);
        if (access(buf, R_OK) == 0)
            return 0;
        snprintf(buf, n, "%s/nativetool.conf", dir);
        if (access(buf, R_OK) == 0)
            return 0;
    }
    return -1;
}

/* 写配置：<程序目录>/.nativetool/conf（按需建目录） */
static int conf_path(char *buf, size_t n)
{
    char state[1200];

    if (state_dir(state, sizeof state) != 0)
        return -1;
    if (mkdir_p(state) != 0)
        return -1;

    snprintf(buf, n, "%s/conf", state);
    return 0;
}

static void conf_load(void)
{
    if (g_conf_loaded)
        return;
    g_conf_loaded = 1;

    char path[1200];
    if (conf_read_path(path, sizeof path) != 0)
        return;

    FILE *f = fopen(path, "r");
    if (!f)
        return;

    char line[1400];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';

        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || !*p)
            continue;

        if (!strncmp(p, "mirror=", 7))
            snprintf(g_mirror, sizeof g_mirror, "%s", p + 7);
        else if (!strncmp(p, "manifest=", 9))
            snprintf(g_conf_manifest, sizeof g_conf_manifest, "%s", p + 9);
        else if (!strncmp(p, "mode=", 5))
            g_conf_mode = !strcmp(p + 5, "cache") ? NT_MODE_CACHE : NT_MODE_CLOUD;
    }
    fclose(f);
}

static int g_persist = 0;   /* 不落任何配置文件：节点每次启动重新测 */

void nt_conf_persist_enable(int on)
{
    g_persist = on ? 1 : 0;
}

static int conf_write(const char *mirror, const char *manifest)
{
    char path[1200];

    if (!g_persist) {
        snprintf(g_mirror, sizeof g_mirror, "%s", mirror ? mirror : "");
        return 0;
    }

    if (conf_path(path, sizeof path) != 0) {
        fprintf(stderr, "%s: 找不到程序所在目录，写不了配置\n", g_prog);
        return 1;
    }

    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "%s: 写不了 %s: %s\n", g_prog, path, strerror(errno));
        return 1;
    }
    fprintf(f, "# nativetool 更新源配置（改完立即生效）\n");
    fprintf(f, "# mirror= 是下载前缀，例如 https://gh-proxy.com/\n");
    if (mirror && *mirror)
        fprintf(f, "mirror=%s\n", mirror);
    if (manifest && *manifest)
        fprintf(f, "manifest=%s\n", manifest);
    fclose(f);

    g_conf_loaded = 0;
    snprintf(g_mirror, sizeof g_mirror, "%s", mirror ? mirror : "");
    snprintf(g_conf_manifest, sizeof g_conf_manifest, "%s", manifest ? manifest : "");

    printf("\n  已保存: %s\n", path);
    if (mirror && *mirror)
        printf("  以后清单从 %s%s 取。\n", mirror, NT_MANIFEST_URL);
    else
        printf("  以后直连 github.com。\n");
    return 0;
}

static const char *manifest_url(void)
{
    static char buf[2400];

    const char *e = getenv("NATIVETOOL_MANIFEST");
    if (e && *e)
        return e;

    conf_load();
    if (g_conf_manifest[0])
        return g_conf_manifest;

    const char *base = NT_MANIFEST_URL;
    if (g_mirror[0] && *base) {
        snprintf(buf, sizeof buf, "%s%s", g_mirror, base);
        return buf;
    }
    if (NT_MANIFEST_URL[0])
        return NT_MANIFEST_URL;
    return NULL;
}

/* 清单里的下载地址是 github.com 的，配了镜像就加前缀。 */
static void apply_mirror(char *url, size_t n)
{
    conf_load();
    if (!g_mirror[0])
        return;

    size_t ml = strlen(g_mirror);
    if (!strncmp(url, g_mirror, ml))
        return;

    char tmp[2600];
    snprintf(tmp, sizeof tmp, "%s%s", g_mirror, url);
    snprintf(url, n, "%s", tmp);
}

int cmd_source(void)
{
    char line[256];

    for (;;) {
        conf_load();

        printf("\n  更新源\n");
        printf("  ────────────────────────────\n");
        printf("  清单地址: %s%s\n",
               g_conf_manifest[0] ? "" : (g_mirror[0] ? g_mirror : ""),
               g_conf_manifest[0] ? g_conf_manifest : NT_MANIFEST_URL);
        printf("  镜像前缀: %s\n", g_mirror[0] ? g_mirror : "（不用镜像，直连 GitHub）");
        printf("\n");
        printf("  1  直连 GitHub（需要能访问 github.com）\n");
        printf("  2  gh-proxy.com 镜像（国内可直连，已实测）\n");
        printf("  3  ghfast.top 镜像（国内可直连，已实测）\n");
        printf("  4  自定义前缀\n");
        printf("  0  返回\n");
        printf("  请输入数字后回车: ");
        fflush(stdout);

        if (!fgets(line, sizeof line, stdin))
            return 0;

        switch (line[0]) {
        case '0':
        case 'q':
        case '\n':
            return 0;
        case '1':
            return conf_write("", "");
        case '2':
            return conf_write("https://gh-proxy.com/", "");
        case '3':
            return conf_write("https://ghfast.top/", "");
        case '4': {
            char pre[512];
            printf("  输入前缀（例如 https://gh-proxy.com/）: ");
            fflush(stdout);
            if (!fgets(pre, sizeof pre, stdin))
                return 0;
            pre[strcspn(pre, "\r\n")] = '\0';
            if (!pre[0]) {
                printf("  没输入，取消。\n");
                continue;
            }
            if (strncmp(pre, "https://", 8) != 0 && strncmp(pre, "http://", 7) != 0) {
                printf("  前缀要以 http:// 或 https:// 开头。\n");
                continue;
            }
            size_t pl = strlen(pre);
            if (pre[pl - 1] != '/')
                strncat(pre, "/", sizeof pre - pl - 1);
            return conf_write(pre, "");
        }
        default:
            printf("  只能输入 0-4。\n");
        }
    }
}

/* ------------------------------------------------------------------ */
/* 节点选择：直连 GitHub 或各镜像站，带握手测速 */

typedef struct { const char *name; const char *prefix; } node_t;

static const node_t g_nodes[] = {
    { "直连 GitHub", ""                        },
    { "gh-proxy",    "https://gh-proxy.com/"    },
    { "ghfast",      "https://ghfast.top/"      },
    { "ghproxy.net", "https://ghproxy.net/"     },
};
#define NT_NODES ((int)(sizeof g_nodes / sizeof g_nodes[0]))
#define NODE_LABEL_W 16

static int g_node_ms[NT_NODES];
static int g_node_kind[NT_NODES];          /* 0 通，1 连不上，2 TLS 握手失败 */
static int g_node_err[NT_NODES];           /* TLS 错误码 */
static int g_node = 0;                     /* 本次运行选中的节点 */

static const char *node_probe_url(int i)
{
    return g_nodes[i].prefix[0] ? g_nodes[i].prefix : "https://github.com/";
}

static int probe_node(int i)
{
    char host[256], port[16], path[512];

    if (parse_url(node_probe_url(i), host, sizeof host,
                  port, sizeof port, path, sizeof path) != 0)
        return -1;

    double t0 = now_sec();
    conn_t c;
    g_quiet = 1;
    g_last_tls_err = 0;
    int rc = conn_open(&c, host, port[0] ? port : "443");
    g_quiet = 0;
    if (rc != 0) {
        g_node_kind[i] = g_last_tls_err ? 2 : 1;
        g_node_err[i]  = g_last_tls_err;
        return -1;
    }
    g_node_kind[i] = 0;
    g_node_err[i]  = 0;
    conn_close(&c);

    return (int)((now_sec() - t0) * 1000.0 + 0.5);
}

static int node_current(void)
{
    conf_load();
    for (int i = 0; i < NT_NODES; i++)
        if (!strcmp(g_nodes[i].prefix, g_mirror))
            return i;
    return -1;
}

/* 并发测速四个节点，最多等 4 秒 */
typedef struct { int idx; int ms; } nprobe_t;

static nprobe_t g_np[NT_NODES];

static void *nprobe_thread(void *arg)
{
    nprobe_t *p = (nprobe_t *)arg;

    p->ms = probe_node(p->idx);
    return NULL;
}

static void nodes_probe_all(void)
{
    pthread_t th[NT_NODES];
    int created[NT_NODES];

    for (int i = 0; i < NT_NODES; i++) {
        g_np[i].idx = i;
        g_np[i].ms  = -2;                 /* -2 还在测，-1 不通 */
        created[i]  = (pthread_create(&th[i], NULL, nprobe_thread, &g_np[i]) == 0);
        if (created[i])
            pthread_detach(th[i]);
        else
            g_np[i].ms = -1;
    }

    for (int t = 0; t < 40; t++) {
        int left = 0;

        for (int i = 0; i < NT_NODES; i++)
            if (g_np[i].ms == -2)
                left++;
        if (!left)
            break;
        usleep(100000);
    }

    for (int i = 0; i < NT_NODES; i++)
        g_node_ms[i] = (g_np[i].ms == -2) ? -1 : g_np[i].ms;
}

static void nodes_print(void)
{
    for (int i = 0; i < NT_NODES; i++) {
        char plain[32];
        const char *color = "";

        if (g_node_ms[i] > 0) {
            snprintf(plain, sizeof plain, "%d ms", g_node_ms[i]);
            color = g_node_ms[i] <= 120 ? ui_c(UI_GRN) : "";
        } else if (g_node_kind[i] == 2) {
            snprintf(plain, sizeof plain, "不通  TLS -0x%04x",
                     (unsigned)-g_node_err[i]);
            color = ui_c(UI_RED);
        } else if (g_node_kind[i] == 1) {
            snprintf(plain, sizeof plain, "不通  连不上");
            color = ui_c(UI_RED);
        } else {
            snprintf(plain, sizeof plain, "?");
            color = ui_c(UI_DIM);
        }

        printf("  %s%d%s  ", ui_c(UI_CYA), i + 1, ui_c(UI_RST));
        ui_pad(g_nodes[i].name, NODE_LABEL_W);

        for (int k = ui_w(plain); k < 16; k++)
            putchar(' ');
        printf("%s%s%s\n", color, plain, ui_c(UI_RST));
    }
}

/* probe=1 先测速；返回选中的节点下标，0 表示直连 */
int nt_pick_node(int probe)
{
    char line[80];

    if (!isatty(STDIN_FILENO)) {
        int cur = node_current();
        return cur >= 0 ? cur : 0;
    }

    if (probe) {
        printf("  %s正在测速...%s\n\n", ui_c(UI_DIM), ui_c(UI_RST));
        nodes_probe_all();
    }

    nodes_print();

    int def = node_current();
    if (def < 0)
        def = 0;

    printf("\n  %s选择节点 [1-%d]（回车 = %d %s）:%s ",
           ui_c(UI_DIM), NT_NODES, def + 1, g_nodes[def].name, ui_c(UI_RST));
    fflush(stdout);

    if (fgets(line, sizeof line, stdin)) {
        char c = line[0];
        if (c >= '1' && c <= '9' && c - '1' < NT_NODES)
            def = c - '1';
    }

    g_node = def;
    conf_write(g_nodes[def].prefix, "");

    printf("  %s✓%s 使用 %s\n", ui_c(UI_GRN), ui_c(UI_RST), g_nodes[def].name);
    return def;
}

static void usage_update(void)
{
    printf("用法: %s update [--check] [--force]\n\n", g_prog);
    printf("  --check   只检查版本，不下载\n");
    printf("  --force   版本相同也重装\n\n");
    printf("清单地址来源（优先级从高到低）:\n");
    printf("  1. 环境变量 NATIVETOOL_MANIFEST\n");
    printf("  2. 编译时 MANIFEST_URL=... 注入\n\n");
    printf("清单是纯文本:\n");
    printf("  version=1.1.0\n");
    printf("  arm64-v8a.url=https://github.com/<owner>/<repo>/releases/latest/download/nativetool-arm64-v8a\n");
    printf("  arm64-v8a.sha256=<64 位十六进制>\n");
}

static int g_updated;

int nt_updated(void)
{
    return g_updated;
}

int cmd_update(int argc, char **argv)
{
    int check_only = 0, force = 0;

    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--check"))
            check_only = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage_update();
            return 0;
        } else {
            fprintf(stderr, "%s: update: 未知参数 %s\n", g_prog, argv[i]);
            usage_update();
            return 2;
        }
    }

    const char *url = manifest_url();
    if (!url) {
        fprintf(stderr, "%s: 没有配置更新清单地址。\n"
                        "  临时: NATIVETOOL_MANIFEST=https://... %s update\n"
                        "  永久: MANIFEST_URL=https://... ./build.sh\n", g_prog, g_prog);
        return 2;
    }

    printf("  %s检查更新...%s\n", ui_c(UI_DIM), ui_c(UI_RST));

    membuf_t mb = { 0 };
    if (http_fetch(url, mem_sink, &mb, 0) != 0 || !mb.data) {
        fprintf(stderr, "%s: 拉取清单失败\n", g_prog);
        free(mb.data);
        return 1;
    }

    char latest[64] = { 0 };
    if (manifest_get(mb.data, "version", latest, sizeof latest) != 0) {
        fprintf(stderr, "%s: 清单缺少 version=\n", g_prog);
        free(mb.data);
        return 1;
    }

    int newer = cmp_version(latest, NT_VERSION) > 0;
    if (!newer && !force) {
        if (cmp_version(latest, NT_VERSION) == 0)
            printf("  %s✓%s 已是最新版本 %s\n",
                   ui_c(UI_GRN), ui_c(UI_RST), NT_VERSION);
        else
            printf("  %s·%s 线上版本 %s 比当前旧，不降级（--force 可强制）\n",
                   ui_c(UI_DIM), ui_c(UI_RST), latest);
        free(mb.data);
        return 0;
    }
    if (check_only) {
        printf("  %s·%s 有新版本 %s\n", ui_c(UI_CYA), ui_c(UI_RST), latest);
        free(mb.data);
        return 0;
    }
    printf("  %s↓%s %s → %s  正在下载\n",
           ui_c(UI_CYA), ui_c(UI_RST), NT_VERSION, latest);

    char key[64], dl_url[2600], sha[80];
    snprintf(key, sizeof key, "%s.url", NT_ABI);
    if (manifest_get(mb.data, key, dl_url, sizeof dl_url) != 0) {
        snprintf(key, sizeof key, "url");
        if (manifest_get(mb.data, key, dl_url, sizeof dl_url) != 0) {
            fprintf(stderr, "%s: 清单里没有 %s.url\n", g_prog, NT_ABI);
            free(mb.data);
            return 1;
        }
    }

    snprintf(key, sizeof key, "%s.sha256", NT_ABI);
    if (manifest_get(mb.data, key, sha, sizeof sha) != 0) {
        snprintf(key, sizeof key, "sha256");
        if (manifest_get(mb.data, key, sha, sizeof sha) != 0)
            sha[0] = '\0';
    }
    free(mb.data);

    char self[1024];
    if (self_path(self, sizeof self) < 0) {
        fprintf(stderr, "%s: 读不到 /proc/self/exe\n", g_prog);
        return 1;
    }

    apply_mirror(dl_url, sizeof dl_url);

    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.new.%d", self, (int)getpid());

    if (download_verify_ex(dl_url, tmp, sha, 1) != 0) {
        unlink(tmp);
        return 1;
    }

    if (chmod(tmp, 0755) != 0) {
        fprintf(stderr, "%s: chmod 失败: %s\n", g_prog, strerror(errno));
        unlink(tmp);
        return 1;
    }

    if (rename(tmp, self) != 0) {
        fprintf(stderr, "%s: 替换 %s 失败: %s\n", g_prog, self, strerror(errno));
        unlink(tmp);
        return 1;
    }

    g_updated = 1;
    printf("  %s✓%s 已更新到 %s\n",
           ui_c(UI_GRN), ui_c(UI_RST), latest);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 给引导器（launcher.c）用的接口                                       */
/* ------------------------------------------------------------------ */

int nt_cmp_version(const char *a, const char *b)
{
    return cmp_version(a, b);
}

int nt_manifest_get(const char *text, const char *key, char *out, size_t cap)
{
    return manifest_get(text, key, out, cap);
}

char *nt_fetch_text(const char *url)
{
    membuf_t mb = { NULL, 0, 0 };

    if (http_fetch(url, mem_sink, &mb, 0) != 0) {
        free(mb.data);
        return NULL;
    }
    return mb.data;
}

/* 公告：清单同目录下的 notice.txt */
char *nt_fetch_notice(void)
{
    char url[768];
    const char *m = nt_manifest_url();
    char *slash;

    if (!m || !*m || strlen(m) + 16 >= sizeof url)
        return NULL;

    snprintf(url, sizeof url, "%s", m);
    slash = strrchr(url, '/');
    if (!slash)
        return NULL;
    snprintf(slash + 1, sizeof url - (size_t)(slash + 1 - url),
             "notice.txt");
    return nt_fetch_text(url);
}

int nt_download_verify_raw(const char *url, const char *dest, const char *expect_sha)
{
    return download_verify_ex(url, dest, expect_sha, 0);
}

int nt_download_verify(const char *url, const char *dest, const char *expect_sha)
{
    return download_verify_ex(url, dest, expect_sha, 1);
}

const char *nt_manifest_url(void)
{
    return manifest_url();
}

const char *nt_mirror_get(void)
{
    return g_mirror;
}

void nt_sha256_hex(const unsigned char *p, size_t n, char out[65])
{
    unsigned char d[32];
    mbedtls_sha256(p, n, d, 0);
    for (int i = 0; i < 32; i++)
        snprintf(out + i * 2, 3, "%02x", d[i]);
    out[64] = '\0';
}

void nt_apply_mirror(char *url, size_t n)
{
    apply_mirror(url, n);
}

int nt_self_path(char *buf, size_t n)
{
    return self_path(buf, n) > 0 ? 0 : -1;
}


/* ---- 本体解密 ---------------------------------------------------- *
 * 磁盘上的本体是 AES-256-CBC 密文：前 16 字节 IV，后面是密文。
 * 密钥编在引导器里，所以只有引导器能把它解开跑起来。
 * 说清楚：这是防止"直接拿去执行/被随手改掉"，不是防住有耐心的逆向。
 */
static const unsigned char NT_PAYLOAD_KEY[32] = {
    0x9f, 0x3c, 0x1d, 0x7a, 0x5b, 0x2e, 0x86, 0x40, 0xc1, 0xa9, 0xd4, 0xf6, 0xb8, 0xe2, 0x03, 0x17, 0x57, 0xac, 0x6e, 0x8d, 0x2f, 0x40, 0x91, 0xb3, 0xc7, 0xd5, 0xa6, 0xe8, 0xf1, 0x02, 0x93, 0x84
};

int nt_decrypt_payload(const unsigned char *in, size_t inlen,
                       unsigned char **out, size_t *outlen)
{
    if (inlen < 32 || ((inlen - 16) & 15u) != 0)
        return -1;

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);

    if (mbedtls_aes_setkey_dec(&aes, NT_PAYLOAD_KEY, 256) != 0) {
        mbedtls_aes_free(&aes);
        return -1;
    }

    unsigned char iv[16];
    memcpy(iv, in, 16);

    size_t n = inlen - 16;
    unsigned char *buf = malloc(n);
    if (!buf) {
        mbedtls_aes_free(&aes);
        return -1;
    }

    if (mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, n, iv, in + 16, buf) != 0) {
        free(buf);
        mbedtls_aes_free(&aes);
        return -1;
    }
    mbedtls_aes_free(&aes);

    unsigned pad = buf[n - 1];
    if (pad < 1 || pad > 16 || (size_t)pad > n) {
        free(buf);
        return -1;
    }
    for (size_t i = n - pad; i < n; i++) {
        if (buf[i] != pad) {
            free(buf);
            return -1;
        }
    }

    *out    = buf;
    *outlen = n - pad;
    return 0;
}

int nt_conf_mode(void)
{
    conf_load();
    return g_conf_mode;
}
