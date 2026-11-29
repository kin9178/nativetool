/*
 * launcher.c —— 引导器
 *
 * 不带参数启动的顺序（全部自动，不用选）：
 *
 *   1. 公告       先用本地缓存秒出，联网后再刷新
 *   2. 节点       并发测速，自动选最快的，不再问人
 *   3. 清单       拉 latest.txt
 *   4. 自更新     引导器有新版本就下载，然后 exec 新版本本身（不回头）
 *   5. 本体       下载密文 → 写进单文件 state → 解密 → memfd 执行
 *
 * 磁盘上留下的东西：
 *   <程序目录>/.nativetool/state        本体密文 + 版本号，就这一个文件
 *   <程序目录>/.nativetool/notice.txt   公告缓存
 *   <程序目录>/.nativetool/conf         设置（镜像前缀）
 *
 * 本体是单文件的二进制格式：
 *   NTST1\n
 *   payload.version=2.6.1\n
 *   launcher.version=2.0.0\n
 *   min.version=2.4.0\n
 *   payload.len=11504\n
 *   \n
 *   <密文原始字节>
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

#define NT_LAUNCHER_VERSION "2.0.0"
#define NT_STATE_MAGIC      "NTST1"
#define NT_PAYLOAD_MAX      (64L << 20)

static const char *g_prog = "nativetool";

static char g_dir[1024];
static char g_state[1200];
static char g_state_file[1400];
static char g_notice[1440];

/* ------------------------------------------------------------------ */
/* 小工具                                                              */

static int file_exists(const char *p)
{
    return access(p, F_OK) == 0;
}

static int mkdir_p(const char *path)
{
    char tmp[1200];

    if (strlen(path) >= sizeof tmp)
        return -1;
    snprintf(tmp, sizeof tmp, "%s", path);

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int dir_of_self(char *dir, size_t n)
{
    char self[4096];

    if (nt_self_path(self, sizeof self) != 0)
        return -1;

    char *slash = strrchr(self, '/');
    if (!slash)
        return -1;
    *slash = '\0';

    snprintf(dir, n, "%s", self);
    return 0;
}

static void setup_paths(void)
{
    snprintf(g_state, sizeof g_state, "%s/" NT_STATE_DIR, g_dir);
    snprintf(g_state_file, sizeof g_state_file, "%s/state", g_state);
    snprintf(g_notice, sizeof g_notice, "%s/notice.txt", g_state);
}

static void read_one_line(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "rb");

    if (n == 0)
        return;
    out[0] = 0;
    if (!f)
        return;

    size_t r = fread(out, 1, n - 1, f);
    fclose(f);
    out[r] = 0;

    char *p = strpbrk(out, "\r\n");
    if (p)
        *p = 0;
}

/* ------------------------------------------------------------------ */
/* 单文件状态：本体密文 + 版本号                                        */

static int state_load(unsigned char **out, size_t *outlen,
                      char *pver, size_t np, char *lver, size_t nl,
                      char *minv, size_t nm)
{
    *out    = NULL;
    *outlen = 0;
    if (np) pver[0] = 0;
    if (nl) lver[0] = 0;
    if (nm) minv[0] = 0;

    FILE *f = fopen(g_state_file, "rb");
    if (!f)
        return -1;

    char line[512];
    long plen = 0;

    if (!fgets(line, sizeof line, f) || strncmp(line, NT_STATE_MAGIC, 5) != 0) {
        fclose(f);
        return -1;
    }

    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0])
            break;
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq++ = '\0';
        if (!strcmp(line, "payload.version"))
            snprintf(pver, np, "%s", eq);
        else if (!strcmp(line, "launcher.version"))
            snprintf(lver, nl, "%s", eq);
        else if (!strcmp(line, "min.version"))
            snprintf(minv, nm, "%s", eq);
        else if (!strcmp(line, "payload.len"))
            plen = strtol(eq, NULL, 10);
    }

    if (plen <= 0 || plen > NT_PAYLOAD_MAX) {
        fclose(f);
        return -1;
    }

    unsigned char *p = malloc((size_t)plen);
    if (!p) {
        fclose(f);
        return -1;
    }
    if (fread(p, 1, (size_t)plen, f) != (size_t)plen) {
        free(p);
        fclose(f);
        return -1;
    }
    fclose(f);

    *out    = p;
    *outlen = (size_t)plen;
    return 0;
}

static int state_save(const char *pver, const char *lver, const char *minv,
                      const unsigned char *buf, size_t len)
{
    char tmp[1600];

    if (mkdir_p(g_state) != 0)
        return -1;

    snprintf(tmp, sizeof tmp, "%s.tmp.%d", g_state_file, (int)getpid());

    FILE *f = fopen(tmp, "wb");
    if (!f)
        return -1;

    fprintf(f, "%s\n", NT_STATE_MAGIC);
    fprintf(f, "payload.version=%s\n", pver ? pver : "");
    fprintf(f, "launcher.version=%s\n", lver ? lver : "");
    fprintf(f, "min.version=%s\n", minv ? minv : "");
    fprintf(f, "payload.len=%zu\n", len);
    fprintf(f, "\n");

    if (fwrite(buf, 1, len, f) != len) {
        fclose(f);
        unlink(tmp);
        return -1;
    }
    fclose(f);

    chmod(tmp, 0600);

    if (rename(tmp, g_state_file) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* 老版本留下的是散文件（payload / payload.version / min.version），
 * 第一次启动时合并进 state，然后删掉散的。                          */
static void state_migrate(void)
{
    char path[1500];

    snprintf(path, sizeof path, "%s/%s", g_state, "nativetool-payload");
    if (!file_exists(path))
        return;

    FILE *f = fopen(path, "rb");
    if (!f)
        return;

    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (n <= 0 || n > NT_PAYLOAD_MAX) {
        fclose(f);
        return;
    }

    unsigned char *b = malloc((size_t)n);
    if (!b) {
        fclose(f);
        return;
    }
    size_t got = fread(b, 1, (size_t)n, f);
    fclose(f);

    if (got != (size_t)n) {
        free(b);
        return;
    }

    char pv[64] = "", mv[64] = "", lv[64] = "";

    snprintf(path, sizeof path, "%s/payload.version", g_state);
    read_one_line(path, pv, sizeof pv);
    snprintf(path, sizeof path, "%s/min.version", g_state);
    read_one_line(path, mv, sizeof mv);
    snprintf(path, sizeof path, "%s/launcher.version", g_state);
    read_one_line(path, lv, sizeof lv);

    if (state_save(pv, lv[0] ? lv : NT_LAUNCHER_VERSION, mv, b, got) == 0) {
        snprintf(path, sizeof path, "%s/%s", g_state, "nativetool-payload");
        unlink(path);
        snprintf(path, sizeof path, "%s/payload.version", g_state);
        unlink(path);
        snprintf(path, sizeof path, "%s/min.version", g_state);
        unlink(path);
        snprintf(path, sizeof path, "%s/launcher.version", g_state);
        unlink(path);
        printf("  已把旧的散文件合并进 %s\n", g_state_file);
    }
    free(b);
}

/* ------------------------------------------------------------------ */
/* 公告                                                                */

static void notice_box(const char *txt, const char *tag)
{
    printf("\n┌─ 公告%s\n", tag ? tag : "");
    for (const char *p = txt; *p; ) {
        const char *nl = strchr(p, '\n');
        int n = nl ? (int)(nl - p) : (int)strlen(p);

        printf("│ %.*s\n", n, p);
        if (!nl)
            break;
        p = nl + 1;
    }
    printf("└─\n");
    fflush(stdout);
}

static char *notice_read(void)
{
    FILE *f = fopen(g_notice, "rb");

    if (!f)
        return NULL;

    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;

    return strdup(buf);
}

static void notice_write(const char *txt)
{
    FILE *f = fopen(g_notice, "wb");

    if (!f)
        return;
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
    chmod(g_notice, 0600);
}

/* 启动第一件事：先把上次的公告打出来，不联网也不等 */
static void notice_show_cached(void)
{
    if (getenv("NT_NO_NOTICE"))
        return;

    char *t = notice_read();
    if (!t)
        return;
    if (!t[0]) {
        free(t);
        return;
    }

    notice_box(t, "（本地缓存）");
    setenv("NATIVETOOL_NOTICE", g_notice, 1);
    free(t);
}

/* 联网后拉一次，有变化就再打一遍 */
static void notice_refresh(void)
{
    if (getenv("NT_NO_NOTICE"))
        return;

    char *t = nt_fetch_notice();
    if (!t)
        return;
    if (!t[0]) {
        free(t);
        return;
    }

    char *old = notice_read();
    if (!old || strcmp(old, t) != 0) {
        notice_box(t, "（已更新）");
        notice_write(t);
    }
    free(old);

    setenv("NATIVETOOL_NOTICE", g_notice, 1);
    free(t);
}

/* ------------------------------------------------------------------ */
/* 清单 / 本体                                                          */

/* 清单里本体的地址：优先密文本体，没有就退回明文 */
static int payload_src(const char *mb, char *url, size_t un, char *sha, size_t sn)
{
    char key[160] = "";

    snprintf(key, sizeof key, "payload.%s.enc.url", NT_ABI);
    nt_manifest_get(mb, key, url, un);
    if (!url[0]) {
        snprintf(key, sizeof key, "payload.%s.url", NT_ABI);
        nt_manifest_get(mb, key, url, un);
    }
    if (!url[0])
        return -1;

    snprintf(key, sizeof key, "payload.%s.enc.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sn);
    if (!sha[0]) {
        snprintf(key, sizeof key, "payload.%s.sha256", NT_ABI);
        nt_manifest_get(mb, key, sha, sn);
    }

    nt_apply_mirror(url, un);
    return 0;
}

static int looks_like_elf(const unsigned char *p, size_t n)
{
    return n >= 4 && p[0] == 0x7f && p[1] == 'E' && p[2] == 'L' && p[3] == 'F';
}

/* 是密文就解密，是明文就直用 */
static int decode(const unsigned char *in, size_t inlen,
                  unsigned char **out, size_t *outlen)
{
    if (looks_like_elf(in, inlen)) {
        unsigned char *p = malloc(inlen);

        if (!p)
            return -1;
        memcpy(p, in, inlen);
        *out    = p;
        *outlen = inlen;
        return 0;
    }
    return nt_decrypt_payload(in, inlen, out, outlen);
}

/* 内存里的 ELF 直接执行：memfd + /proc/self/fd/N */
static int exec_mem(const unsigned char *buf, size_t len, char **argv)
{
    if (len < 4096 || !looks_like_elf(buf, len)) {
        fprintf(stderr, "%s: 解出来的不是可执行的 ELF\n", g_prog);
        return -1;
    }

    long fd = syscall(SYS_memfd_create, "nativetool-payload", 0);
    if (fd < 0) {
        fprintf(stderr, "%s: memfd_create 失败: %s，改用临时文件执行\n",
                g_prog, strerror(errno));

        char tmp[1400];
        snprintf(tmp, sizeof tmp, "%s/run.%d", g_state, (int)getpid());

        int t = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0700);
        if (t < 0) {
            fprintf(stderr, "%s: 写不了 %s: %s\n", g_prog, tmp, strerror(errno));
            return -1;
        }
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(t, buf + off, len - off);
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                close(t);
                return -1;
            }
            off += (size_t)w;
        }
        close(t);
        chmod(tmp, 0700);

        execv(tmp, argv);
        fprintf(stderr, "%s: 执行失败: %s\n", g_prog, strerror(errno));
        unlink(tmp);
        return -1;
    }

    size_t off = 0;
    while (off < len) {
        ssize_t w = write((int)fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close((int)fd);
            fprintf(stderr, "%s: 写 memfd 失败: %s\n", g_prog, strerror(errno));
            return -1;
        }
        off += (size_t)w;
    }

    if (lseek((int)fd, 0, SEEK_SET) != 0) {
        close((int)fd);
        return -1;
    }

    char p[64];
    snprintf(p, sizeof p, "/proc/self/fd/%ld", fd);

    execv(p, argv);

    fprintf(stderr, "%s: 内存执行被拦: %s，改用临时文件执行\n",
            g_prog, strerror(errno));
    close((int)fd);

    char tmp[1400];
    snprintf(tmp, sizeof tmp, "%s/run.%d", g_state, (int)getpid());
    int t = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    if (t < 0)
        return -1;
    off = 0;
    while (off < len) {
        ssize_t w = write(t, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(t);
            return -1;
        }
        off += (size_t)w;
    }
    close(t);
    chmod(tmp, 0700);

    execv(tmp, argv);
    fprintf(stderr, "%s: 启动本体失败: %s\n", g_prog, strerror(errno));
    unlink(tmp);
    return -1;
}

static char **build_argv(int argc, char **argv)
{
    char **nargv = calloc((size_t)argc + 1, sizeof(char *));

    if (!nargv)
        return NULL;
    nargv[0] = "nativetool";
    for (int i = 1; i < argc; i++)
        nargv[i] = argv[i];
    nargv[argc] = NULL;
    return nargv;
}

/* 跑起来；成功就再也不返回 */
static int run_body(unsigned char *raw, size_t rawlen, int argc, char **argv)
{
    unsigned char *exe = NULL;
    size_t exelen = 0;

    if (decode(raw, rawlen, &exe, &exelen) != 0) {
        fprintf(stderr, "%s: 本体解不开（密钥不对或内容损坏）\n", g_prog);
        return -1;
    }

    char **nargv = build_argv(argc, argv);
    if (!nargv) {
        free(exe);
        return -1;
    }

    exec_mem(exe, exelen, nargv);

    free(nargv);
    free(exe);
    return -1;
}

static void print_version(int mode)
{
    unsigned char *b = NULL;
    size_t n = 0;
    char pver[64] = "", lver[64] = "", mver[64] = "";

    if (state_load(&b, &n, pver, sizeof pver, lver, sizeof lver, mver, sizeof mver) != 0)
        snprintf(pver, sizeof pver, "（未安装）");
    free(b);

    printf("%s %s（引导器）\n", g_prog, NT_LAUNCHER_VERSION);
    printf("  本体  : %s\n", pver[0] ? pver : "（未安装）");
    printf("  模式  : %s\n", mode == NT_MODE_CLOUD ? "云（不落地）" : "加密缓存");
    printf("  单文件: %s\n", g_state_file);
    printf("  ABI   : %s\n", NT_ABI);
}

/* ------------------------------------------------------------------ */
/* 引导器自更新：下载完 exec 新版本，不回头                             */

static int self_update(const char *mb)
{
    char want[64] = "", key[160] = "", url[2048] = "", sha[160] = "";

    nt_manifest_get(mb, "launcher.version", want, sizeof want);
    if (!want[0] || nt_cmp_version(want, NT_LAUNCHER_VERSION) <= 0)
        return 0;

    snprintf(key, sizeof key, "launcher.%s.url", NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "launcher.%s.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);

    if (!url[0])
        return 0;

    nt_apply_mirror(url, sizeof url);

    char self[4096];
    if (nt_self_path(self, sizeof self) != 0 || !file_exists(self))
        return 0;

    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.new.%d", self, (int)getpid());

    printf("  引导器有新版本 %s，正在更新...\n", want);
    fflush(stdout);

    if (nt_download_verify(url, tmp, sha) != 0) {
        unlink(tmp);
        fprintf(stderr, "%s: 引导器更新失败，本次继续用旧版\n", g_prog);
        return 0;
    }

    if (chmod(tmp, 0755) != 0 || rename(tmp, self) != 0) {
        unlink(tmp);
        fprintf(stderr, "%s: 引导器更新失败（文件被占用？），本次继续用旧版\n", g_prog);
        return 0;
    }

    return 1;
}

static void restart_self(int argc, char **argv)
{
    char self[4096];

    if (nt_self_path(self, sizeof self) != 0)
        return;

    char **nargv = calloc((size_t)argc + 2, sizeof(char *));
    if (!nargv)
        return;

    int k = 0;
    nargv[k++] = self;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--force") != 0)
            nargv[k++] = argv[i];
    nargv[k] = NULL;

    execv(self, nargv);

    fprintf(stderr, "%s: 重启进新版本失败: %s\n", g_prog, strerror(errno));
    free(nargv);
}

/* ------------------------------------------------------------------ */
/* 清单拿到之后：更新本体并运行                                         */

static int run_from_manifest(char *mb, int mode, int force, int only_update,
                             int argc, char **argv)
{
    char want[64] = "", minv[64] = "", fstr[16] = "";
    char url[2048] = "", sha[160] = "";
    char pver[64] = "", lver[64] = "", mver[64] = "";

    unsigned char *raw = NULL;
    size_t rawlen = 0;
    int have;

    nt_manifest_get(mb, "payload.version", want, sizeof want);
    nt_manifest_get(mb, "min.version", minv, sizeof minv);
    nt_manifest_get(mb, "force", fstr, sizeof fstr);

    if (payload_src(mb, url, sizeof url, sha, sizeof sha) != 0) {
        fprintf(stderr, "%s: 清单里没有本体的地址\n", g_prog);
        return 1;
    }

    have = (state_load(&raw, &rawlen, pver, sizeof pver,
                       lver, sizeof lver, mver, sizeof mver) == 0);

    int enforce = 0;

    if (minv[0] && pver[0] && nt_cmp_version(pver, minv) < 0) {
        printf("  强制更新：本地 %s 低于最低可运行版本 %s\n", pver, minv);
        enforce = 1;
    }
    if (fstr[0] == '1' && pver[0] && want[0] && nt_cmp_version(pver, want) < 0) {
        printf("  强制更新：更新源要求本次必须升到 %s\n", want);
        enforce = 1;
    }

    int need = force || enforce || !have || !want[0] ||
               nt_cmp_version(want, pver) > 0;

    if (need) {
        printf("  下载本体 %s%s...\n", want[0] ? want : "?",
               mode == NT_MODE_CLOUD ? "（只进内存）" : "");
        fflush(stdout);

        unsigned char *dl = NULL;
        size_t dlen = 0;
        int rc = nt_download_to_mem(url, sha, &dl, &dlen);

        if (rc != 0) {
            if (enforce || !have) {
                fprintf(stderr, "%s: 本体下载失败%s\n", g_prog,
                        enforce ? "（强制更新，不能跳过）" : "");
                free(raw);
                return 1;
            }
            fprintf(stderr, "%s: 下载失败，先用本地 %s\n", g_prog,
                    pver[0] ? pver : "?");
        } else if (mode == NT_MODE_CLOUD) {
            free(raw);
            raw    = dl;
            rawlen = dlen;
            snprintf(pver, sizeof pver, "%s", want[0] ? want : pver);
            have = 1;
        } else {
            if (state_save(want[0] ? want : pver, NT_LAUNCHER_VERSION,
                           minv[0] ? minv : mver, dl, dlen) != 0) {
                fprintf(stderr, "%s: 写不进 %s（%s），改用云模式\n",
                        g_prog, g_state_file, strerror(errno));
                mode = NT_MODE_CLOUD;
                free(raw);
                raw    = dl;
                rawlen = dlen;
                have = 1;
            } else {
                free(raw);
                raw    = dl;
                rawlen = dlen;
                snprintf(pver, sizeof pver, "%s", want[0] ? want : pver);
                have = 1;
                printf("  本体已存进 %s（%zu 字节，就一个文件）\n",
                       g_state_file, rawlen);
            }
        }
    } else {
        printf("  本体 %s 已是最新\n", pver[0] ? pver : "?");
    }

    if (!have || !raw) {
        fprintf(stderr, "%s: 没有可运行的本体\n", g_prog);
        free(raw);
        return 1;
    }

    if (only_update) {
        printf("  本体 %s 已就绪\n", pver[0] ? pver : "?");
        free(raw);
        return 0;
    }

    run_body(raw, rawlen, argc, argv);
    free(raw);
    return 1;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    updater_set_prog(g_prog);

    if (dir_of_self(g_dir, sizeof g_dir) != 0) {
        fprintf(stderr, "%s: 找不到自己的路径\n", g_prog);
        return 1;
    }
    setup_paths();

    int force = 0, only_update = 0, show_ver = 0, show_nodes = 0;
    int no_node = 0, mode_override = -1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--update"))
            only_update = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--cloud"))
            mode_override = NT_MODE_CLOUD;
        else if (!strcmp(argv[i], "--disk"))
            mode_override = NT_MODE_ENCRYPTED;
        else if (!strcmp(argv[i], "--nodes"))
            show_nodes = 1;
        else if (!strcmp(argv[i], "--no-node-test"))
            no_node = 1;
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V"))
            show_ver = 1;
    }

    int mode = mode_override >= 0 ? mode_override : nt_conf_mode();
    if (mode != NT_MODE_CLOUD)
        mode = NT_MODE_ENCRYPTED;

    if (show_nodes)
        return nt_cmd_nodes();

    if (show_ver) {
        print_version(mode);
        return 0;
    }

    /* 1. 公告先出来（本地缓存，不联网也不等） */
    notice_show_cached();

    /* 2. 节点：并发测速，自动选最快的 */
    if (!no_node)
        nt_autoselect_node();

    /* 3. 老版本留下的散文件，合并成单文件 */
    state_migrate();

    /* 4. 清单 */
    const char *mu = nt_manifest_url();
    char *mb = mu ? nt_fetch_text(mu) : NULL;

    if (!mb) {
        unsigned char *raw = NULL;
        size_t rawlen = 0;
        char pver[64] = "", lver[64] = "", mver[64] = "";

        int have = (state_load(&raw, &rawlen, pver, sizeof pver,
                               lver, sizeof lver, mver, sizeof mver) == 0);

        if (have && mver[0] && pver[0] && nt_cmp_version(pver, mver) < 0) {
            fprintf(stderr, "%s: 当前 %s 低于最低可运行版本 %s，必须联网更新后才能运行\n",
                    g_prog, pver, mver);
            free(raw);
            return 1;
        }

        if (have && !force && mode != NT_MODE_CLOUD) {
            printf("  连不上更新源，先用本地本体 %s 启动\n",
                   pver[0] ? pver : "?");
            run_body(raw, rawlen, argc, argv);
            free(raw);
            return 1;
        }

        free(raw);
        fprintf(stderr, "%s: 取不到清单 %s\n", g_prog, mu ? mu : "(未配置)");
        fprintf(stderr, "  nativetool --nodes   手动挑节点（带测速）\n");
        fprintf(stderr, "  NATIVETOOL_MANIFEST=<清单地址>   临时换清单\n");
        return 1;
    }

    /* 5. 公告刷新（有变化才再打） */
    notice_refresh();

    /* 6. 引导器自己更新 → 直接 exec 新版本 */
    if (self_update(mb)) {
        printf("  引导器已更新，直接重启进新版本\n");
        fflush(stdout);
        restart_self(argc, argv);
        printf("  （重启没成功，继续用旧代码跑）\n");
    }

    /* 7. 本体 */
    int rc = run_from_manifest(mb, mode, force, only_update, argc, argv);

    free(mb);
    return rc;
}
