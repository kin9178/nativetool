/*
 * launcher.c —— 唯一需要安装的那个文件
 *
 * 顺序固定：
 *   1. 测速，选节点
 *   2. 取清单
 *   3. 引导器自己要不要更新（要就换掉自己再重新载入）
 *   4. 取免责声明并打印
 *   5. 本体：本地 sha256 与清单一致就直接跑，否则下载覆盖
 *   6. 运行本体
 *
 * 磁盘上只留一个文件：<程序目录>/.nativetool/payload
 */
#define _GNU_SOURCE

#include "manifest.h"
#include "net.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

static char g_self[1200];
static char g_dir[1024];
static char g_state[1100];
static char g_payload[1200];

static int g_force, g_quiet, g_no_notice, g_offline;
static int g_want_node = -1;

static void usage(void)
{
    printf("\n  用法: nativetool [选项] [-- 本体参数...]\n\n"
           "    --nodes, -N     只测速，不下载\n"
           "    --node N        直接指定节点（1-%d）\n"
           "    --force         不管本地，重新下载本体\n"
           "    --offline       不联网，直接跑本地本体\n"
           "    --no-notice     不显示免责声明\n"
           "    --quiet         不画进度条\n"
           "    --version, -v   版本号\n"
           "    --help, -h      这份帮助\n\n", nt_node_count());
}

static void die(const char *msg)
{
    ui_fail(msg);
    exit(1);
}

static int mkdir_p(const char *path)
{
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s", path);

    for (char *q = tmp + 1; *q; q++) {
        if (*q == '/') {
            *q = '\0';
            mkdir(tmp, 0700);
            *q = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static void setup_paths(void)
{
    if (nt_self_path(g_self, sizeof g_self) != 0)
        die("读不到自己的路径（/proc/self/exe）");

    char *slash = strrchr(g_self, '/');
    if (slash) {
        size_t n = (size_t)(slash - g_self);
        if (n >= sizeof g_dir)
            n = sizeof g_dir - 1;
        memcpy(g_dir, g_self, n);
        g_dir[n] = '\0';
    } else {
        snprintf(g_dir, sizeof g_dir, ".");
    }

    snprintf(g_state, sizeof g_state, "%s/.nativetool", g_dir);
    snprintf(g_payload, sizeof g_payload, "%s/payload", g_state);
}

/* ------------------------------------------------------------------ */
/* 1. 选节点                                                           */
/* ------------------------------------------------------------------ */

static int choose_node(void)
{
    int n = nt_node_count();
    int ms[8], kind[8], err[8];

    printf("\n  %s正在测速（最多 4 秒）…%s\n", ui_c(UI_DIM), ui_c(UI_RESET));
    nt_nodes_probe(ms, kind, err);

    int best = -1, best_ms = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (ms[i] >= 0 && ms[i] < best_ms) {
            best = i;
            best_ms = ms[i];
        }
    }

    printf("\n");
    for (int i = 0; i < n; i++)
        ui_node_line(i + 1, nt_node_at(i)->name, ms[i], kind[i], err[i],
                     i == best, i == g_want_node);
    printf("\n");

    if (g_want_node >= 0 && g_want_node < n)
        return g_want_node;

    if (!ui_tty()) {
        if (best < 0)
            die("所有节点都不通：检查网络或 VPN");
        return best;
    }

    if (best >= 0)
        printf("  %s选择节点 [1-%d]（回车 = %d %s）：%s", ui_c(UI_DIM), n,
               best + 1, nt_node_at(best)->name, ui_c(UI_RESET));
    else
        printf("  %s选择节点 [1-%d]：%s", ui_c(UI_DIM), n, ui_c(UI_RESET));
    fflush(stdout);

    char line[64];
    if (fgets(line, sizeof line, stdin)) {
        int v = atoi(line);
        if (v >= 1 && v <= n)
            return v - 1;
    }

    if (best < 0)
        die("所有节点都不通：检查网络或 VPN");
    printf("\n");
    return best;
}

static void show_nodes_only(void)
{
    int n = nt_node_count();
    int ms[8], kind[8], err[8];

    printf("\n  %s测速中…%s\n\n", ui_c(UI_DIM), ui_c(UI_RESET));
    nt_nodes_probe(ms, kind, err);

    int best = -1, best_ms = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (ms[i] >= 0 && ms[i] < best_ms) {
            best = i;
            best_ms = ms[i];
        }
    }
    for (int i = 0; i < n; i++)
        ui_node_line(i + 1, nt_node_at(i)->name, ms[i], kind[i], err[i], i == best, 0);
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* 2. 清单                                                             */
/* ------------------------------------------------------------------ */

static char *fetch_manifest(int node)
{
    const char *env = getenv("NT_MANIFEST_URL");
    char url[2048];

    snprintf(url, sizeof url, "%s", (env && *env) ? env : nt_manifest_default());
    nt_url_with_node(url, sizeof url, node);

    printf("  %s清单%s %s\n", ui_c(UI_DIM), ui_c(UI_RESET), url);

    char *text = nt_fetch_text(url);
    if (!text)
        die("取不到清单：网络不通，或这个节点挂了");

    char ver[64];
    if (nt_manifest_parse(text, "version", ver, sizeof ver) == 0)
        printf("  %s线上版本%s %s\n\n", ui_c(UI_DIM), ui_c(UI_RESET), ver);

    return text;
}

/* ------------------------------------------------------------------ */
/* 3. 引导器自更新                                                      */
/* ------------------------------------------------------------------ */

static void maybe_self_update(const char *mf, int node, char **argv)
{
    if (getenv("NT_SELF_UPDATED"))
        return;

    char ver[64], url[2048], sha[80];
    char ku[96], ks[96];

    if (nt_manifest_parse(mf, "launcher.version", ver, sizeof ver) != 0)
        return;
    if (nt_cmp_version(ver, NT_LAUNCHER_VERSION) <= 0)
        return;

    snprintf(ku, sizeof ku, "launcher.url.%s", NT_ABI);
    snprintf(ks, sizeof ks, "launcher.sha256.%s", NT_ABI);
    if (nt_manifest_parse(mf, ku, url, sizeof url) != 0 ||
        nt_manifest_parse(mf, ks, sha, sizeof sha) != 0) {
        ui_warn("清单里没有启动器的下载地址，跳过自更新");
        return;
    }

    nt_url_with_node(url, sizeof url, node);

    printf("  %s发现启动器新版 %s（当前 %s）%s\n", ui_c(UI_GREEN), ver,
           NT_LAUNCHER_VERSION, ui_c(UI_RESET));

    if (nt_download_file(url, g_self, sha, 1) != 0) {
        ui_warn("启动器更新失败，先用当前版本继续");
        return;
    }

    ui_ok("启动器已更新，重新载入");
    setenv("NT_SELF_UPDATED", "1", 1);
    execv(g_self, argv);
    ui_warn("重新载入失败，继续运行");
}

/* ------------------------------------------------------------------ */
/* 4. 免责声明                                                          */
/* ------------------------------------------------------------------ */

static void show_notice(const char *mf, int node)
{
    if (g_no_notice)
        return;

    char url[2048];
    if (nt_manifest_parse(mf, "notice.url", url, sizeof url) != 0)
        return;

    nt_url_with_node(url, sizeof url, node);

    char *txt = nt_fetch_text(url);
    if (!txt)
        return;

    ui_box("免责声明", txt, strlen(txt));
    free(txt);
}

/* ------------------------------------------------------------------ */
/* 5. 本体                                                             */
/* ------------------------------------------------------------------ */

static void ensure_payload(const char *mf, int node)
{
    char ver[64] = { 0 }, url[2048] = { 0 }, sha[80] = { 0 };
    char ku[96], ks[96];

    snprintf(ku, sizeof ku, "url.%s", NT_ABI);
    snprintf(ks, sizeof ks, "sha256.%s", NT_ABI);

    nt_manifest_parse(mf, "version", ver, sizeof ver);
    if (nt_manifest_parse(mf, ku, url, sizeof url) != 0 ||
        nt_manifest_parse(mf, ks, sha, sizeof sha) != 0)
        die("清单不完整：缺 url 或 sha256");

    nt_url_with_node(url, sizeof url, node);

    char have[65];
    if (!g_force && nt_sha256_file(g_payload, have) == 0 && !strcmp(have, sha)) {
        printf("  %s本体%s %s（已是最新）\n", ui_c(UI_DIM), ui_c(UI_RESET), ver);
        return;
    }

    if (g_offline)
        die("本地没有可用本体，而你指定了 --offline");

    printf("  %s下载本体 %s…%s\n", ui_c(UI_DIM), ver, ui_c(UI_RESET));

    if (nt_download_file(url, g_payload, sha, 1) != 0)
        die("本体下载失败（网络断了，或 sha256 对不上）");

    ui_ok("本体已就绪");
}

/* ------------------------------------------------------------------ */
/* 6. 运行                                                             */
/* ------------------------------------------------------------------ */

static void run_payload(char **fwd, int nfwd)
{
    if (nt_check_elf(g_payload, 0) != 0)
        die("本地本体不是可执行文件");

    char **nargv = calloc((size_t)nfwd + 2, sizeof *nargv);
    if (!nargv)
        die("内存不够");

    nargv[0] = g_payload;
    for (int i = 0; i < nfwd; i++)
        nargv[i + 1] = fwd[i];

    printf("\n  %s启动%s %s\n\n", ui_c(UI_DIM), ui_c(UI_RESET), g_payload);
    fflush(stdout);

    nt_exec_file(g_payload, nargv);
    int err = errno;

    /* 私有目录被禁止 exec（W^X）时，只在内存里跑 */
    if (err == EACCES || err == EPERM) {
        size_t len = 0;
        unsigned char *data = nt_read_file(g_payload, &len);
        if (data) {
            ui_warn("目录不允许执行，改在内存里运行");
            nt_exec_mem(data, len, g_state, nargv);
        }
    }

    printf("  起不来：%s\n", strerror(err));
    exit(1);
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    char *fwd[32];
    int nfwd = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) {
            for (int j = i + 1; j < argc && nfwd < 32; j++)
                fwd[nfwd++] = argv[j];
            break;
        } else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-v")) {
            printf("nativetool %s（启动器 %s，%s）\n", NT_VERSION,
                   NT_LAUNCHER_VERSION, NT_ABI);
            return 0;
        } else if (!strcmp(argv[i], "--nodes") || !strcmp(argv[i], "-N")) {
            setup_paths();
            show_nodes_only();
            return 0;
        } else if (!strcmp(argv[i], "--node") && i + 1 < argc) {
            g_want_node = atoi(argv[++i]) - 1;
        } else if (!strcmp(argv[i], "--force")) {
            g_force = 1;
        } else if (!strcmp(argv[i], "--quiet")) {
            g_quiet = 1;
        } else if (!strcmp(argv[i], "--no-notice")) {
            g_no_notice = 1;
        } else if (!strcmp(argv[i], "--offline")) {
            g_offline = 1;
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage();
            return 0;
        } else if (argv[i][0] == '-') {
            printf("  不认识的参数：%s\n", argv[i]);
            usage();
            return 1;
        }
    }

    setup_paths();
    nt_net_set_prog("nativetool");
    if (g_quiet)
        ui_progress_enable(0);

    ui_banner(NT_VERSION, NT_ABI, NT_LAUNCHER_VERSION);

    if (mkdir_p(g_state) != 0)
        die("建不了 .nativetool 目录");

    if (g_offline) {
        if (nt_check_elf(g_payload, 0) != 0)
            die("本地没有本体，不能 --offline");
        run_payload(fwd, nfwd);
    }

    int node = choose_node();

    char *mf = fetch_manifest(node);
    maybe_self_update(mf, node, argv);
    show_notice(mf, node);
    ensure_payload(mf, node);
    free(mf);

    run_payload(fwd, nfwd);
    return 0;
}
