/*
 * launcher.c —— 引导器
 *
 * 不带参数启动（全自动）：
 *
 *   [1] 公告      从本地包里读，秒出
 *   [2] 节点      并发测速，自动选最快的
 *   [3] 清单      拉 latest.txt
 *   [4] 自更新    引导器有新版本就下载，然后 exec 新版本自己
 *   [5] 本体      下载包 → 覆盖本地包 → 校验 → memfd 执行
 *
 * 磁盘上只有一个文件：
 *
 *   <程序目录>/.nativetool/bundle
 *
 * 它同时装着：本体、本体版本、引导器版本、最低版本、公告、当前节点。
 * 没有 conf、没有 notice.txt、没有 payload.version —— 全部在这一个包里。
 *
 * 包的格式（文本头 + 二进制体）：
 *
 *   NTB1\n
 *   payload.version=4.0.0\n
 *   launcher.version=3.0.0\n
 *   min.version=3.0.0\n
 *   payload.len=11504\n
 *   payload.sha256=<64 hex>\n      ← 解密后明文的 sha256
 *   notice.len=230\n
 *   mirror=https://gh-proxy.com/\n
 *   \n
 *   <payload.len 字节本体><notice.len 字节公告>
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include "updater.h"
#include "version.h"

#ifndef SYS_memfd_create
#  ifdef __NR_memfd_create
#    define SYS_memfd_create __NR_memfd_create
#  endif
#endif

#define NT_LAUNCHER_VERSION "3.0.1"
#define NT_BUNDLE_MAGIC     "NTB1"
#define NT_BUNDLE_MAX       (64L << 20)

static const char *g_prog = "nativetool";

static char g_dir[1024];
static char g_state[1200];
static char g_bundle[1400];

/* ------------------------------------------------------------------ */
/* 小工具                                                              */

static const char *self_path(void)
{
    static char p[1024];
    if (nt_self_path(p, sizeof p) != 0) p[0] = '\0';
    return p;
}


static int mkdir_p(const char *path)
{
    char tmp[1400];
    size_t n = strlen(path);
    if (n >= sizeof tmp) return -1;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static void setup_paths(void)
{
    if (nt_self_path(g_dir, sizeof g_dir) != 0) snprintf(g_dir, sizeof g_dir, "/data/local/tmp");
    else {
        char *slash = strrchr(g_dir, '/');
        if (slash) *slash = '\0';
    }
    snprintf(g_state, sizeof g_state, "%s/" NT_STATE_DIR, g_dir);
    snprintf(g_bundle, sizeof g_bundle, "%s/bundle", g_state);
}

static unsigned char *read_all(const char *path, size_t *len)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    if (st.st_size <= 0 || st.st_size > NT_BUNDLE_MAX) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char *buf = malloc((size_t)st.st_size);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    if (rd != (size_t)st.st_size) { free(buf); return NULL; }
    *len = rd;
    return buf;
}

/* ------------------------------------------------------------------ */
/* 本地包                                                              */

typedef struct {
    char pver[64];
    char lver[64];
    char minv[64];
    char mirror[512];
    char psha[80];
    size_t plen;
    size_t nlen;
    unsigned char *raw;
    size_t rawlen;
    const unsigned char *payload;
    const char *notice;
} bundle_t;

static void hdr_get(const char *hdr, const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    const char *p = hdr;
    out[0] = '\0';
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *e = strchr(v, '\n');
            size_t len = e ? (size_t)(e - v) : strlen(v);
            if (len >= n) len = n - 1;
            memcpy(out, v, len);
            out[len] = '\0';
            return;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
}

static int bundle_parse(bundle_t *b)
{
    memset(b, 0, sizeof *b);
    unsigned char *raw = read_all(g_bundle, &b->rawlen);
    if (!raw) return -1;
    b->raw = raw;

    if (b->rawlen < 8 || memcmp(raw, NT_BUNDLE_MAGIC, 4) != 0) return -1;

    const char *hdr = (const char *)raw + 4;
    const char *blank = strstr(hdr, "\n\n");
    if (!blank) return -1;
    size_t hlen = (size_t)(blank - hdr);
    if (hlen > 8192) return -1;

    char hdrbuf[8192];
    memcpy(hdrbuf, hdr, hlen);
    hdrbuf[hlen] = '\0';
    const char *h = hdrbuf;
    if (*h == '\n') h++;

    hdr_get(h, "payload.version", b->pver, sizeof b->pver);
    hdr_get(h, "launcher.version", b->lver, sizeof b->lver);
    hdr_get(h, "min.version", b->minv, sizeof b->minv);
    hdr_get(h, "mirror", b->mirror, sizeof b->mirror);
    hdr_get(h, "payload.sha256", b->psha, sizeof b->psha);
    char tmp[32];
    hdr_get(h, "payload.len", tmp, sizeof tmp);
    b->plen = (size_t)strtoul(tmp, NULL, 10);
    hdr_get(h, "notice.len", tmp, sizeof tmp);
    b->nlen = (size_t)strtoul(tmp, NULL, 10);

    const unsigned char *body = (const unsigned char *)blank + 2;
    size_t off = (size_t)(body - raw);
    if (b->plen == 0 || off + b->plen + b->nlen > b->rawlen) return -1;

    b->payload = body;
    b->notice = (const char *)(body + b->plen);
    return 0;
}

static void bundle_free(bundle_t *b)
{
    free(b->raw);
    b->raw = NULL;
}

static int bundle_rewrite_mirror(const char *prefix)
{
    bundle_t b;
    if (bundle_parse(&b) != 0) return -1;

    char hdr[8192];
    int hl = snprintf(hdr, sizeof hdr,
                      NT_BUNDLE_MAGIC "\n"
                      "payload.version=%s\n"
                      "launcher.version=%s\n"
                      "min.version=%s\n"
                      "payload.len=%zu\n"
                      "payload.sha256=%s\n"
                      "notice.len=%zu\n"
                      "mirror=%s\n"
                      "\n",
                      b.pver, b.lver, b.minv, b.plen, b.psha, b.nlen, prefix ? prefix : "");
    if (hl <= 0) { bundle_free(&b); return -1; }

    char tmp[1500];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", g_bundle, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) { bundle_free(&b); return -1; }
    int ok = fwrite(hdr, 1, (size_t)hl, f) == (size_t)hl
             && fwrite(b.payload, 1, b.plen, f) == b.plen
             && (b.nlen == 0 || fwrite(b.notice, 1, b.nlen, f) == b.nlen);
    fclose(f);
    bundle_free(&b);
    if (!ok) { unlink(tmp); return -1; }
    chmod(tmp, 0600);
    if (rename(tmp, g_bundle) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 公告                                                                */

static void notice_box(const char *txt, size_t nlen, const char *tag)
{
    if (!txt || nlen == 0) return;
    while (nlen > 0 && (txt[nlen - 1] == '\n' || txt[nlen - 1] == '\r')) nlen--;
    if (nlen == 0) return;

    printf("\n  ┌─ 公告");
    if (tag && tag[0]) printf("（%s）", tag);
    printf(" ────────────────────────────\n");
    size_t start = 0;
    while (start < nlen) {
        size_t end = start;
        while (end < nlen && txt[end] != '\n') end++;
        printf("  │ ");
        fwrite(txt + start, 1, end - start, stdout);
        printf("\n");
        if (end < nlen) end++;
        start = end;
    }
    printf("  └──────────────────────────────────────────\n");
}

/* ------------------------------------------------------------------ */
/* 执行本体                                                            */

static int looks_like_elf(const unsigned char *p, size_t n)
{
    return n > 16 && p[0] == 0x7f && p[1] == 'E' && p[2] == 'L' && p[3] == 'F';
}

static int decode(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen)
{
    if (!looks_like_elf(in, inlen))
        return -1;

    unsigned char *c = malloc(inlen);
    if (!c) return -1;
    memcpy(c, in, inlen);
    *out = c; *outlen = inlen;
    return 0;
}

static int exec_mem(const unsigned char *buf, size_t len, char **argv)
{
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "nativetool-payload", 0);
#endif
    if (fd >= 0) {
        size_t off = 0;
        int wok = 1;
        while (off < len) {
            ssize_t w = write(fd, buf + off, len - off);
            if (w <= 0) { wok = 0; break; }
            off += (size_t)w;
        }
        if (wok && lseek(fd, 0, SEEK_SET) >= 0) {
            char path[64];
            snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
            execv(path, argv);
        }
        close(fd);
    }

    /* memfd 不行就落地再执行（Android 10+ W^X 兜底） */
    char tmp[1500];
    snprintf(tmp, sizeof tmp, "%s/run.%d", g_state, (int)getpid());
    int f = open(tmp, O_CREAT | O_WRONLY | O_TRUNC, 0700);
    if (f < 0) { printf("  ! 写不出临时文件: %s\n", strerror(errno)); return -1; }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(f, buf + off, len - off);
        if (w <= 0) { close(f); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    close(f);
    execv(tmp, argv);
    unlink(tmp);
    return -1;
}

static char **build_argv(int argc, char **argv)
{
    char **nargv = malloc(sizeof(char *) * (size_t)(argc + 2));
    if (!nargv) return NULL;
    int j = 1;
    nargv[0] = (char *)g_prog;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--force") == 0) continue;
        nargv[j++] = argv[i];
    }
    nargv[j] = NULL;
    return nargv;
}

static int run_bundle(bundle_t *b, int argc, char **argv)
{
    unsigned char *plain = NULL;
    size_t plen = 0;
    if (decode(b->payload, b->plen, &plain, &plen) != 0) {
        printf("  ! 解不开本体（密钥不匹配或包坏了）\n");
        return -1;
    }
    if (b->psha[0]) {
        char got[80];
        nt_sha256_hex(plain, plen, got);
        if (strcmp(got, b->psha) != 0) {
            printf("  ! 本体校验失败（%s != %s），拒绝运行\n", got, b->psha);
            free(plain);
            return -1;
        }
    }
    char **nargv = build_argv(argc, argv);
    if (!nargv) { free(plain); return -1; }
    int rc = exec_mem(plain, plen, nargv);
    printf("  ! 起不来（%s）\n", strerror(errno));
    free(nargv);
    free(plain);
    return rc;
}

/* ------------------------------------------------------------------ */
/* 自更新                                                              */

static int self_update(const char *mb)
{
    char want[64];
    nt_manifest_get(mb, "launcher.version", want, sizeof want);
    if (!want[0]) return 0;
    if (nt_cmp_version(NT_LAUNCHER_VERSION, want) >= 0) return 0;

    char key[96];
    char url[1024];
    char sha[80];
    snprintf(key, sizeof key, "launcher.%s.url", NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "launcher.%s.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);
    if (!url[0] || !sha[0]) return 0;

    nt_apply_mirror(url, sizeof url);
    printf("\n  引导器有新版本 %s，正在更新...\n", want);
    if (nt_download_verify(url, self_path(), sha) != NT_DL_OK) return 0;
    printf("  引导器已更新，直接重启进新版本\n");
    return 1;
}

static int restart_self(int argc, char **argv)
{
    const char *self = self_path();
    if (!self || !self[0]) return -1;
    char **nargv = malloc(sizeof(char *) * (size_t)(argc + 2));
    if (!nargv) return -1;
    nargv[0] = (char *)self;
    int j = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--force") == 0) continue;
        nargv[j++] = argv[i];
    }
    nargv[j] = NULL;
    execv(self, nargv);
    free(nargv);
    return -1;
}

/* ------------------------------------------------------------------ */
/* 主流程                                                              */

static void print_version(void)
{
    bundle_t b;
    printf("  nativetool 引导器 %s，本体 ", NT_LAUNCHER_VERSION);
    if (bundle_parse(&b) == 0) {
        printf("%s（包 %zu 字节）\n", b.pver[0] ? b.pver : "未知", b.rawlen);
        bundle_free(&b);
    } else {
        printf("未安装\n");
    }
}

static void usage(void)
{
    printf("用法: %s [选项] [本体参数...]\n\n", g_prog);
    printf("不带任何参数启动，自动完成：公告 → 测速选节点 → 更新引导器 → 更新本体 → 运行\n\n");
    printf("  0    交互菜单（等同不带参数）\n");
    printf("  1    先更新，再进本体菜单\n");
    printf("  2    只更新，不启动\n");
    printf("  3    下载节点（带测速）\n");
    printf("  4    版本信息\n");
    printf("  5    帮助\n\n");
    printf("选项:\n");
    printf("  --force          强制重新下载本体\n");
    printf("  --cloud          本体直接从内存 execve，不落盘\n");
    printf("  --disk           本体解出来后写磁盘再跑（默认内存执行）\n");
    printf("  --no-node-test   跳过测速，直接用包里记着的节点\n");
    printf("  --version        只打印版本\n");
    printf("  -h, --help       这个帮助\n\n");
    printf("只有一个文件：%s\n", g_bundle);
    printf("（本体 / 本体版本 / 引导器版本 / 最低版本 / 公告 / 节点 全在里面）\n");
}

int main(int argc, char **argv)
{
    setup_paths();
    updater_set_prog(g_prog);
    nt_conf_persist_enable(0);

    int mode = -1;
    int force = 0;
    int only_update = 0;
    int no_node_test = 0;
    char *body_args[32];
    int body_n = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--force") == 0) force = 1;
        else if (strcmp(a, "--cloud") == 0) { /* 内存执行本来就是默认 */ }
        else if (strcmp(a, "--disk") == 0) { /* 已废弃，保留兼容 */ }
        else if (strcmp(a, "--no-node-test") == 0) no_node_test = 1;
        else if (strcmp(a, "--version") == 0) { print_version(); return 0; }
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { usage(); return 0; }
        else if (strcmp(a, "--update") == 0) only_update = 1;
        else if (strcmp(a, "--nodes") == 0 || strcmp(a, "-N") == 0) { nt_cmd_nodes(); return 0; }
        else if (a[0] >= '0' && a[0] <= '5' && a[1] == '\0') mode = a[0] - '0';
        else body_args[body_n++] = argv[i];
    }
    body_args[body_n] = NULL;
    if (mode == 2) only_update = 1;
    if (mode == 3) { nt_cmd_nodes(); return 0; }
    if (mode == 4) { print_version(); return 0; }
    if (mode == 5) { usage(); return 0; }

    /* ---------- [1] 公告：包里带着，秒出 ---------- */
    bundle_t b;
    int have = (bundle_parse(&b) == 0);
    if (have) {
        notice_box(b.notice, b.nlen, b.pver);
        printf("\n  本地本体 %s，引导器 %s\n",
               b.pver[0] ? b.pver : "未知", NT_LAUNCHER_VERSION);
    } else {
        printf("\n  第一次运行，本地还没有包\n");
    }

    if (mkdir_p(g_state) != 0) {
        printf("  ! 目录不可写：%s\n", g_state);
        if (have) { int rc = run_bundle(&b, argc, argv); bundle_free(&b); return rc; }
        return 1;
    }

    /* ---------- [2] 测速选节点 ---------- */
    if (!no_node_test) {
        nt_autoselect_node();
        const char *cur = nt_mirror_get();
        if (have && strcmp(cur ? cur : "", b.mirror) != 0)
            bundle_rewrite_mirror(cur ? cur : "");
    }

    /* ---------- [3] 清单 ---------- */
    const char *mu = nt_manifest_url();
    printf("\n[3] 清单 %s\n", mu ? mu : "(未设置)");

    char *mb = (mu && mu[0]) ? nt_fetch_text(mu) : NULL;
    if (!mb) {
        printf("  ! 拉不到清单：网络不通或当前节点失效\n");
        printf("  换节点重试：./nativetool --nodes\n");
        if (b.raw) bundle_free(&b);
        return 1;
    }
    size_t mblen = strlen(mb);

    if (mblen < 8) {
        printf("  ! 清单是空的，发布端可能没上传 latest.txt\n");
        free(mb);
        if (b.raw) bundle_free(&b);
        return 1;
    }

    /* ---------- [4] 引导器自更新 ---------- */
    if (self_update(mb)) {
        free(mb);
        if (have) bundle_free(&b);
        restart_self(argc, argv);
    }

    /* ---------- [5] 本体 ---------- */
    char want[64];
    nt_manifest_get(mb, "payload.version", want, sizeof want);
    char minv[64];
    nt_manifest_get(mb, "min.version", minv, sizeof minv);

    int need = force || !have;
    if (have && want[0] && nt_cmp_version(b.pver, want) > 0) need = 1;
    if (have && minv[0] && nt_cmp_version(b.pver, minv) < 0) need = 1;

    if (!need) {
        printf("  本体 %s 已是最新，直接运行\n", have ? b.pver : "?");
        free(mb);
        int rc = have ? run_bundle(&b, argc, argv) : 1;
        if (have) bundle_free(&b);
        return rc;
    }

    char key[96];
    char url[1024];
    char sha[80];
    snprintf(key, sizeof key, "bundle.%s.url", NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "bundle.%s.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);
    if (!url[0]) {
        snprintf(key, sizeof key, "payload.%s.url", NT_ABI);
        nt_manifest_get(mb, key, url, sizeof url);
        snprintf(key, sizeof key, "payload.%s.sha256", NT_ABI);
        nt_manifest_get(mb, key, sha, sizeof sha);
    }
    if (!url[0]) {
        printf("  ! 清单里没有本体地址\n");
        int rc = have ? run_bundle(&b, argc, argv) : 1;
        if (have) bundle_free(&b);
        free(mb);
        return rc;
    }

    nt_apply_mirror(url, sizeof url);
    printf("\n  下载本体 %s...\n", want[0] ? want : "?");

    char tmp[1500];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", g_bundle, (int)getpid());
    int drc = nt_download_verify_raw(url, tmp, sha[0] ? sha : NULL);
    if (drc != NT_DL_OK || rename(tmp, g_bundle) != 0) {
        unlink(tmp);
        printf("  ! 下载失败（%d）\n", drc);
        int rc = have ? run_bundle(&b, argc, argv) : 1;
        if (have) bundle_free(&b);
        free(mb);
        return rc;
    }
    chmod(g_bundle, 0600);
    if (have) bundle_free(&b);
    free(mb);

    if (bundle_parse(&b) != 0) {
        printf("  ! 下载下来的包解析失败\n");
        return 1;
    }
    printf("  已存成 %s（%zu 字节，就这一个文件）\n", g_bundle, b.rawlen);

    if (only_update) {
        printf("  更新完成：本体 %s，未启动\n", b.pver);
        bundle_free(&b);
        return 0;
    }

    printf("\n  启动本体 %s\n", b.pver[0] ? b.pver : "?");
    int rc = run_bundle(&b, argc, argv);
    bundle_free(&b);
    return rc;
}
