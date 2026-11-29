/*
 * launcher.c —— 引导器（下载器）
 *
 * 一个 ELF 干两件事：更新自己、把本体（payload）取下来。
 *
 * 启动流程（不带参数）：
 *
 *   [1] 公告      拉 notice.txt，打出来
 *   [2] 节点      列出节点，手动选（可测速）
 *   [3] 清单      拉 latest.txt
 *   [4] 自更新    引导器有新版本 → 下载 → 原子替换 → execv 新版本
 *   [5] 本体      payload.<abi>.enc.url → 下载 → sha256 → AES 解密
 *                → 校验 ELF → memfd 直接执行
 *
 * 磁盘上不留任何东西：没有 conf，没有 payload 文件，没有版本号文件。
 * 本体只在内存里，进程结束就没了（下次启动重新拉，只有 11 KB）。
 *
 * 清单里用到的字段：
 *
 *   version=5.4.0                         引导器版本
 *   arm64-v8a.url=https://...             引导器自己
 *   arm64-v8a.sha256=<64 hex>
 *   payload.version=5.4.0                 本体版本
 *   payload.arm64-v8a.enc.url=https://... 本体（AES-256-CBC 密文，前 16 字节 IV）
 *   payload.arm64-v8a.enc.sha256=<64 hex>
 *   payload.arm64-v8a.url=https://...     本体（明文，引导器会跳过解密）
 *   payload.arm64-v8a.sha256=<64 hex>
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

#include "ui.h"
#include "updater.h"
#include "version.h"

#ifndef SYS_memfd_create
#  ifdef __NR_memfd_create
#    define SYS_memfd_create __NR_memfd_create
#  endif
#endif

#define PAYLOAD_MAX (64u << 20)

static const char *g_prog = "nativetool";

static const char *self_path(void)
{
    static char p[1024];

    if (nt_self_path(p, sizeof p) != 0)
        p[0] = '\0';
    return p;
}

static void banner(void)
{
    printf("\n  %snativetool%s %s  %s·%s  %s%s%s\n",
           ui_c(UI_B), ui_c(UI_RST), NT_VERSION,
           ui_c(UI_DIM), ui_c(UI_RST),
           ui_c(UI_DIM), NT_ABI, ui_c(UI_RST));
    ui_rule(44);
}

static int is_elf(const unsigned char *p, size_t n)
{
    return n > 4 && p[0] == 0x7f && p[1] == 'E' && p[2] == 'L' && p[3] == 'F';
}

/* ------------------------------------------------------------------ */
/* 公告                                                                */

static void notice_show(void)
{
    char *txt = nt_fetch_notice();

    if (!txt || !txt[0]) {
        free(txt);
        return;
    }

    size_t n = strlen(txt);
    while (n > 0 && (txt[n - 1] == '\n' || txt[n - 1] == '\r'))
        n--;

    printf("\n");
    size_t i = 0, first = 1;
    while (i < n) {
        size_t j = i;
        while (j < n && txt[j] != '\n')
            j++;
        if (first) {
            printf("  %s▌ 公告%s\n", ui_c(UI_CYA), ui_c(UI_RST));
            first = 0;
        }
        printf("  %s▌%s ", ui_c(UI_CYA), ui_c(UI_RST));
        fwrite(txt + i, 1, j - i, stdout);
        printf("\n");
        i = (j < n) ? j + 1 : j;
    }
    free(txt);
}

/* ------------------------------------------------------------------ */
/* 清单                                                                */

static char *fetch_manifest(void)
{
    const char *url = nt_manifest_url();

    if (!url || !*url) {
        printf("  %s✗ 没有更新源%s\n", ui_c(UI_RED), ui_c(UI_RST));
        return NULL;
    }

    printf("  %s·%s 拉取清单\n", ui_c(UI_DIM), ui_c(UI_RST));
    char *t = nt_fetch_text(url);
    if (!t) {
        printf("  %s✗ 拉不到清单%s\n", ui_c(UI_RED), ui_c(UI_RST));
        printf("    %s\n", url);
        return NULL;
    }
    return t;
}

/* 引导器自更新：换了返回 1，没换返回 0，失败返回 -1 */
static int self_update(const char *text)
{
    char ver[32] = "", url[1024] = "", sha[80] = "", key[64];
    const char *self = self_path();
    char tmp[1200];

    if (!self[0])
        return 0;
    if (nt_manifest_get(text, "version", ver, sizeof ver) != 0)
        return 0;
    if (nt_cmp_version(ver, NT_VERSION) <= 0)
        return 0;

    snprintf(key, sizeof key, "%s.url", NT_ABI);
    if (nt_manifest_get(text, key, url, sizeof url) != 0) {
        printf("  %s✗ 清单里没有引导器地址%s\n", ui_c(UI_RED), ui_c(UI_RST));
        return -1;
    }
    snprintf(key, sizeof key, "%s.sha256", NT_ABI);
    nt_manifest_get(text, key, sha, sizeof sha);
    nt_apply_mirror(url, sizeof url);

    printf("  %s↑%s 引导器有新版本 %s（当前 %s）\n",
           ui_c(UI_CYA), ui_c(UI_RST), ver, NT_VERSION);

    snprintf(tmp, sizeof tmp, "%s.new.%ld", self, (long)getpid());
    if (nt_download_verify(url, tmp, sha) != 0) {
        printf("  %s✗ 下载失败%s\n", ui_c(UI_RED), ui_c(UI_RST));
        unlink(tmp);
        return -1;
    }

    chmod(tmp, 0755);
    if (rename(tmp, self) != 0) {
        printf("  %s✗ 替换失败: %s%s\n", ui_c(UI_RED), strerror(errno), ui_c(UI_RST));
        unlink(tmp);
        return -1;
    }

    printf("  %s✓%s 引导器已更新到 %s\n", ui_c(UI_GRN), ui_c(UI_RST), ver);
    return 1;
}

static void restart_self(int argc, char **argv)
{
    const char *self = self_path();
    char *nargv[256];
    int i;

    if (!self[0])
        return;
    if (argc > 255)
        argc = 255;

    for (i = 0; i < argc; i++)
        nargv[i] = argv[i];
    nargv[0] = (char *)self;
    nargv[i] = NULL;

    printf("  %s↻%s 载入新版本...\n", ui_c(UI_DIM), ui_c(UI_RST));
    fflush(stdout);
    execv(self, nargv);
}

/* ------------------------------------------------------------------ */
/* 本体                                                                */

static int exec_mem(const unsigned char *buf, size_t len, int argc, char **argv)
{
    int fd;
    size_t off = 0;
    char fdpath[64];
    char *nargv[256];
    int i;

    fd = (int)syscall(SYS_memfd_create, "nativetool-payload", 0);
    if (fd < 0) {
        printf("  %s✗ 内存执行不可用（memfd_create: %s）%s\n",
               ui_c(UI_RED), strerror(errno), ui_c(UI_RST));
        return 1;
    }

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            printf("  %s✗ 写入内存失败: %s%s\n", ui_c(UI_RED), strerror(errno), ui_c(UI_RST));
            close(fd);
            return 1;
        }
        off += (size_t)w;
    }

    snprintf(fdpath, sizeof fdpath, "/proc/self/fd/%d", fd);

    if (argc > 255)
        argc = 255;
    for (i = 0; i < argc; i++)
        nargv[i] = argv[i];
    nargv[0] = (char *)"nativetool";
    nargv[i] = NULL;

    execv(fdpath, nargv);

    printf("  %s✗ 内存执行被系统拦下: %s%s\n", ui_c(UI_RED), strerror(errno), ui_c(UI_RST));
    printf("    %s（Android 10+ 可能限制从内存执行）%s\n", ui_c(UI_DIM), ui_c(UI_RST));
    close(fd);
    return 1;
}

static int run_payload(const char *text, int argc, char **argv)
{
    char ver[32] = "", key[96], url[1024] = "", sha[80] = "";
    unsigned char *raw = NULL, *elf = NULL;
    size_t rlen = 0, elen = 0;
    int enc = 1, rc;

    nt_manifest_get(text, "payload.version", ver, sizeof ver);

    snprintf(key, sizeof key, "payload.%s.enc.url", NT_ABI);
    if (nt_manifest_get(text, key, url, sizeof url) != 0) {
        enc = 0;
        snprintf(key, sizeof key, "payload.%s.url", NT_ABI);
        if (nt_manifest_get(text, key, url, sizeof url) != 0) {
            printf("  %s✗ 清单里没有本体%s\n", ui_c(UI_RED), ui_c(UI_RST));
            return 1;
        }
    }

    if (enc)
        snprintf(key, sizeof key, "payload.%s.enc.sha256", NT_ABI);
    else
        snprintf(key, sizeof key, "payload.%s.sha256", NT_ABI);
    nt_manifest_get(text, key, sha, sizeof sha);

    nt_apply_mirror(url, sizeof url);

    printf("  %s·%s 下载本体 %s\n", ui_c(UI_DIM), ui_c(UI_RST), ver[0] ? ver : "");

    rc = nt_download_to_mem(url, sha, &raw, &rlen);
    if (rc != NT_DL_OK) {
        printf("  %s✗ 本体下载失败%s（%s）\n", ui_c(UI_RED), ui_c(UI_RST),
               rc == NT_DL_SHA ? "sha256 不一致" : "网络错误");
        free(raw);
        return 1;
    }

    elf = raw;
    elen = rlen;
    if (enc) {
        if (nt_decrypt_payload(raw, rlen, &elf, &elen) != 0) {
            printf("  %s✗ 本体解密失败%s\n", ui_c(UI_RED), ui_c(UI_RST));
            free(raw);
            return 1;
        }
        free(raw);
    }

    if (!is_elf(elf, elen)) {
        printf("  %s✗ 解出来的不是 ELF%s\n", ui_c(UI_RED), ui_c(UI_RST));
        free(elf);
        return 1;
    }

    printf("  %s✓%s 本体就绪（%zu 字节，内存中）\n", ui_c(UI_GRN), ui_c(UI_RST), elen);
    fflush(stdout);

    rc = exec_mem(elf, elen, argc, argv);
    free(elf);
    return rc;
}

/* ------------------------------------------------------------------ */
/* 命令行                                                              */

static void usage(void)
{
    printf("\n  %s用法%s  nativetool [命令]\n\n", ui_c(UI_B), ui_c(UI_RST));
    printf("  不带参数    公告 → 选节点 → 自更新 → 取本体并运行\n");
    printf("  version     版本号\n");
    printf("  nodes       下载节点（可选测速）\n");
    printf("  update      只更新引导器自己\n");
    printf("  help        本帮助\n");
    printf("  —— 以下转给本体 ——\n");
    printf("  info / cat / ls / sleep / help\n");
}

static int is_launcher_cmd(const char *c)
{
    return !strcmp(c, "version") || !strcmp(c, "-v") || !strcmp(c, "--version") ||
           !strcmp(c, "nodes") || !strcmp(c, "--nodes") ||
           !strcmp(c, "update") || !strcmp(c, "--update") ||
           !strcmp(c, "help") || !strcmp(c, "-h") || !strcmp(c, "--help");
}

static int cmd_update_only(void)
{
    char *text;
    int rc;

    banner();
    nt_pick_node(1);
    text = fetch_manifest();
    if (!text)
        return 1;
    rc = self_update(text);
    free(text);

    if (rc == 1) {
        printf("  %s✓%s 已是新版本\n", ui_c(UI_GRN), ui_c(UI_RST));
        return 0;
    }
    if (rc == 0)
        printf("  %s·%s 引导器已是最新版本 %s\n", ui_c(UI_DIM), ui_c(UI_RST), NT_VERSION);
    return rc < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    char *text;
    int rc;

    if (argc > 0 && argv[0] && argv[0][0])
        g_prog = argv[0];
    updater_set_prog(g_prog);
    nt_progress_enable(1);

    if (argc > 1 && is_launcher_cmd(argv[1])) {
        const char *c = argv[1];

        if (!strcmp(c, "version") || !strcmp(c, "-v") || !strcmp(c, "--version")) {
            printf("nativetool %s (%s) · 引导器\n", NT_VERSION, NT_ABI);
            return 0;
        }
        if (!strcmp(c, "nodes") || !strcmp(c, "--nodes")) {
            banner();
            return nt_pick_node(1) == 0 ? 0 : 1;
        }
        if (!strcmp(c, "update") || !strcmp(c, "--update"))
            return cmd_update_only();
        usage();
        return 0;
    }

    /* 不带参数（或带本体的命令）：完整启动流程 */
    banner();
    notice_show();
    nt_pick_node(1);

    text = fetch_manifest();
    if (!text) {
        printf("\n  %s✗ 拿不到清单，本体就无法启动%s\n", ui_c(UI_RED), ui_c(UI_RST));
        printf("    %s试试 ./nativetool nodes 换个节点%s\n", ui_c(UI_DIM), ui_c(UI_RST));
        return 1;
    }

    rc = self_update(text);
    if (rc == 1) {
        free(text);
        restart_self(argc, argv);
        /* execv 失败才会走到这里 */
        printf("  %s✗ 重启失败，请手动再运行一次%s\n", ui_c(UI_RED), ui_c(UI_RST));
        return 1;
    }

    rc = run_payload(text, argc, argv);
    free(text);
    return rc;
}
