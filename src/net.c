/*
 * net.c —— 用内置 mbedTLS 直接说 HTTPS
 *
 * 不依赖 curl / wget / APK / Java：证书链取自 Android 系统的
 * /apex/com.android.conscrypt/cacerts 与 /system/etc/security/cacerts。
 */
#define _GNU_SOURCE

#include "net.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/time.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#define MAX_REDIRECT 5
#define TEXT_MAX     (256 * 1024)     /* 清单/公告这类小文件的上限 */
#define BLOB_MAX     (64u << 20)      /* 本体上限 */

static const char *g_prog = "nativetool";
static int g_quiet;
static int g_last_err = NT_ERR_NONE;
static int g_last_code;

void nt_net_set_prog(const char *name)
{
    if (name && *name)
        g_prog = name;
}

void nt_net_set_quiet(int on)
{
    g_quiet = on;
}

int nt_net_last_error(void) { return g_last_err; }
int nt_net_last_code(void)  { return g_last_code; }

static void tls_error(const char *what, int ret)
{
    g_last_err = NT_ERR_TLS;
    g_last_code = ret;
    if (g_quiet)
        return;

    char msg[256];
    mbedtls_strerror(ret, msg, sizeof msg);
    printf("   证书/加密层失败：%s（%s，-0x%04x）\n", what, msg, (unsigned)-ret);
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
        printf("   只支持 https:// 地址：%s\n", url);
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

    if (slash) {
        const char *last = strrchr(slash, '/');
        if (last) {
            snprintf(out, cap, "%.*s/%s", (int)(last - base), base, loc);
            return;
        }
    }
    snprintf(out, cap, "%.*s/%s", (int)origin_len, base, loc);
}

/* ------------------------------------------------------------------ */
/* 连接：TCP + TLS                                                      */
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

    g_last_err = NT_ERR_NONE;
    g_last_code = 0;

    ret = mbedtls_ctr_drbg_seed(&c->ctr_drbg, mbedtls_entropy_func, &c->entropy,
                                (const unsigned char *)"nativetool", 10);
    if (ret != 0) {
        tls_error("随机数初始化失败", ret);
        goto fail;
    }

    ret = mbedtls_net_connect(&c->net, host, port, MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) {
        g_last_err = NT_ERR_TCP;
        g_last_code = ret;
        if (!g_quiet)
            printf("   连不上 %s:%s\n", host, port);
        goto fail;
    }

    {
        /* 不设超时的话，TCP 连上但对方不回包会一直卡着 */
        struct timeval tv = { 10, 0 };
        setsockopt(c->net.fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
        setsockopt(c->net.fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);
    }

    ret = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        tls_error("ssl 配置失败", ret);
        goto fail;
    }

    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->ctr_drbg);
    mbedtls_ssl_conf_read_timeout(&c->conf, 15000);

    if (load_system_cas(&c->cacert) == 0) {
        if (!g_quiet)
            printf("   读不到系统 CA 证书，没法校验证书\n");
        g_last_err = NT_ERR_TLS;
        goto fail;
    }
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->cacert, NULL);

    ret = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (ret != 0) {
        tls_error("ssl 初始化失败", ret);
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

static int read_chunked(conn_t *c, nt_sink_fn sink, void *ctx)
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
        br_readline(c, line, sizeof line);
    }
}

/* ------------------------------------------------------------------ */
/* HTTP GET                                                            */
/* ------------------------------------------------------------------ */

static int g_dl_want;   /* 这次传输要不要画进度 */

void nt_net_progress(int on)
{
    g_dl_want = on;
}

static int http_get(const char *url, nt_sink_fn sink, void *ctx, int depth)
{
    if (depth > MAX_REDIRECT) {
        printf("   重定向太多次了\n");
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
            printf("   请求发不出去\n");
            conn_close(&c);
            return -1;
        }
        off += (size_t)w;
    }

    char line[1024];
    if (br_readline(&c, line, sizeof line) != 0) {
        printf("   服务器没回应\n");
        conn_close(&c);
        return -1;
    }

    int code = 0;
    if (sscanf(line, "HTTP/%*d.%*d %d", &code) != 1) {
        printf("   响应看不懂：%s\n", line);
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
        return http_get(next, sink, ctx, depth + 1);
    }

    if (code != 200) {
        printf("   HTTP %d：%s\n", code, url);
        conn_close(&c);
        return -1;
    }

    if (g_dl_want)
        ui_progress_begin(chunked || clen <= 0 ? 0 : (size_t)clen);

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
                ui_progress_tick((size_t)got);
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
                ui_progress_tick((size_t)got);
        }
    }

    if (g_dl_want)
        ui_progress_end();

    if (rc != 0)
        printf("   下载中断：%s\n", url);
    conn_close(&c);
    return rc;
}

int nt_http_get(const char *url, nt_sink_fn sink, void *ctx)
{
    return http_get(url, sink, ctx, 0);
}

/* ------------------------------------------------------------------ */
/* 各种 sink                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len, cap;
} textbuf_t;

static int text_sink(void *ctx, const void *data, size_t len)
{
    textbuf_t *m = ctx;
    if (m->len + len + 1 > TEXT_MAX)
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

char *nt_fetch_text(const char *url)
{
    textbuf_t m;
    memset(&m, 0, sizeof m);

    int old = g_dl_want;
    nt_net_progress(0);
    int rc = http_get(url, text_sink, &m, 0);
    nt_net_progress(old);

    if (rc != 0 || !m.data) {
        free(m.data);
        return NULL;
    }
    return m.data;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int nt_probe_host(const char *host, const char *port, int *kind, int *err)
{
    double t0 = now_sec();
    conn_t c;

    if (conn_open(&c, host, port) != 0) {
        if (kind)
            *kind = nt_net_last_error() ? nt_net_last_error() : NT_ERR_TCP;
        if (err)
            *err = nt_net_last_code();
        return -1;
    }
    conn_close(&c);
    return (int)((now_sec() - t0) * 1000.0 + 0.5);
}

typedef struct {
    int fd;
    int failed;
} file_sink_t;

static int file_sink(void *ctx, const void *data, size_t len)
{
    file_sink_t *f = ctx;
    const unsigned char *p = data;
    size_t left = len;

    while (left > 0) {
        ssize_t w = write(f->fd, p, left);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            f->failed = 1;
            return -1;
        }
        p += w;
        left -= (size_t)w;
    }
    return 0;
}

typedef struct {
    unsigned char *data;
    size_t len, cap;
} blob_t;

static int blob_sink(void *ctx, const void *data, size_t len)
{
    blob_t *b = ctx;

    if (b->len + len > BLOB_MAX)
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
    return 0;
}

static int sha_equal(const char *got, const char *want)
{
    if (!want || !*want)
        return 1;
    for (int i = 0; i < 64; i++) {
        char a = got[i], b = want[i];
        if (!b)
            return 0;
        if (a >= 'A' && a <= 'F')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'F')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return 0;
    }
    return 1;
}

int nt_download_file(const char *url, const char *dest, const char *expect_sha,
                     int want_elf)
{
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", dest, (int)getpid());

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) {
        printf("   写不了 %s：%s\n", tmp, strerror(errno));
        return -1;
    }

    file_sink_t f = { fd, 0 };
    int old = g_dl_want;
    nt_net_progress(1);
    int rc = http_get(url, file_sink, &f, 0);
    nt_net_progress(old);

    if (rc != 0 || f.failed) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    close(fd);

    char hex[65];
    if (nt_sha256_file(tmp, hex) != 0) {
        unlink(tmp);
        return -1;
    }
    if (!sha_equal(hex, expect_sha)) {
        printf("   校验失败：期望 %s\n             实际 %s\n", expect_sha, hex);
        unlink(tmp);
        return -1;
    }
    if (want_elf && nt_check_elf(tmp, 1) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dest) != 0) {
        printf("   改名失败：%s\n", strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

int nt_download_mem(const char *url, const char *expect_sha,
                    unsigned char **out, size_t *outlen)
{
    blob_t b;
    memset(&b, 0, sizeof b);

    int old = g_dl_want;
    nt_net_progress(1);
    int rc = http_get(url, blob_sink, &b, 0);
    nt_net_progress(old);

    if (rc != 0 || !b.data) {
        free(b.data);
        return NT_ERR_TCP;
    }

    char hex[65];
    nt_sha256_hex(b.data, b.len, hex);
    if (!sha_equal(hex, expect_sha)) {
        printf("   校验失败：期望 %s\n             实际 %s\n", expect_sha, hex);
        free(b.data);
        return NT_ERR_TLS;
    }

    *out = b.data;
    *outlen = b.len;
    return 0;
}
