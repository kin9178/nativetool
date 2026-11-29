/*
 * main.c —— 本体（payload）
 *
 * 这个文件编译出来就是「本体」：一个 11 KB 左右的纯 ELF，没有任何网络代码。
 * 它自己不知道更新的事——由引导器（nativetool）负责下载、校验、解密，
 * 然后从内存里直接执行它。
 *
 * 所以本体永远不会在磁盘上留下文件（v5.4.0 起：内存执行，不落盘）。
 *
 * 构建： ./build.sh                 （默认编引导器）
 *        TARGET=payload ./build.sh  （只编本体）
 */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/utsname.h>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#include "ui.h"
#include "version.h"

static const char *g_self = "nativetool";

static void die(const char *what)
{
    fprintf(stderr, "%s: %s: %s\n", g_self, what, strerror(errno));
    exit(1);
}

static const char *prop(const char *key)
{
    static char buf[PROP_VALUE_MAX];
    buf[0] = '\0';
#if defined(__ANDROID__)
    __system_property_get(key, buf);
#endif
    return buf[0] ? buf : "-";
}

/* 打印 /proc 里指定前缀的行，例如 "Uid:" */
static void dump_proc_lines(const char *path, const char *const *prefixes, int n)
{
    FILE *f = fopen(path, "r");
    char line[256];
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        for (int i = 0; i < n; i++) {
            size_t len = strlen(prefixes[i]);
            if (strncmp(line, prefixes[i], len) == 0) {
                printf("  %s", line);
                break;
            }
        }
    }
    fclose(f);
}

static void cmd_info(void)
{
    struct utsname u;
    if (uname(&u) != 0)
        die("uname");

    printf("== 内核 / ABI ==\n");
    printf("  sysname    : %s\n", u.sysname);
    printf("  release    : %s\n", u.release);
    printf("  version    : %s\n", u.version);
    printf("  machine    : %s\n", u.machine);
    printf("  build abi  : %s\n", NT_ABI);
    printf("  pointer    : %u bit\n", (unsigned)(sizeof(void *) * 8));
    printf("  page size  : %ld\n", sysconf(_SC_PAGESIZE));

    printf("== 设备 ==\n");
    printf("  model      : %s\n", prop("ro.product.model"));
    printf("  device     : %s\n", prop("ro.product.device"));
    printf("  android    : %s (sdk %s)\n", prop("ro.build.version.release"),
           prop("ro.build.version.sdk"));
    printf("  build type : %s\n", prop("ro.build.type"));
    printf("  abi list   : %s\n", prop("ro.product.cpu.abilist"));

    printf("== 进程 ==\n");
    printf("  pid/ppid   : %d / %d\n", getpid(), getppid());
    printf("  uid/euid   : %d / %d\n", getuid(), geteuid());
    printf("  gid        : %d\n", getgid());

    const char *prefixes[] = { "Uid:", "Gid:", "Seccomp:", "NoNewPrivs:" };
    dump_proc_lines("/proc/self/status", prefixes, 4);

    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        exe[n] = '\0';
        printf("  exe        : %s\n", exe);
    }

    FILE *f = fopen("/proc/uptime", "r");
    if (f) {
        double up = 0;
        if (fscanf(f, "%lf", &up) == 1)
            printf("  uptime     : %.0f s\n", up);
        fclose(f);
    }

    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = '\0';
            printf("  %s\n", line);
        }
        fclose(f);
    }
}

static int cmd_cat(const char *path)
{
    char buf[8192];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        die(path);

    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            die(path);
        }
        if (n == 0)
            break;
        if (write(STDOUT_FILENO, buf, (size_t)n) != n)
            die("write");
    }
    close(fd);
    return 0;
}

static int cmd_ls(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        die(path);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        printf("%c %s\n", e->d_type == DT_DIR ? 'd' : '-', e->d_name);
    }
    closedir(d);
    return 0;
}

static int cmd_sleep(const char *arg)
{
    char *end = NULL;
    long sec = strtol(arg, &end, 10);
    if (!end || *end || sec < 0) {
        fprintf(stderr, "%s: sleep: 需要非负整数秒\n", g_self);
        return 2;
    }
    while (sec-- > 0)
        sleep(1);
    return 0;
}

static void usage(void)
{
    printf("用法: %s [命令] [参数]\n\n", g_self);
    printf("本体（由引导器 nativetool 从内存直接执行，不落盘）\n\n");
    printf("命令:\n");
    printf("  info              设备 / 进程信息\n");
    printf("  cat <文件>        按字节输出文件\n");
    printf("  ls [目录]         列目录\n");
    printf("  sleep <秒>        休眠\n");
    printf("  version           版本号\n");
    printf("  help              本帮助\n");
}

static int cmd_menu(void)
{
    char line[64];

    for (;;) {
        printf("\n");
        ui_rule(44);
        printf("  %s1%s  ", ui_c(UI_CYA), ui_c(UI_RST));
        ui_pad("设备信息", 16);
        printf("  %s2%s  版本\n", ui_c(UI_CYA), ui_c(UI_RST));
        printf("  %s3%s  ", ui_c(UI_CYA), ui_c(UI_RST));
        ui_pad("帮助", 16);
        printf("  %s0%s  退出\n", ui_c(UI_CYA), ui_c(UI_RST));
        ui_rule(44);
        printf("  %s选择 [0-3，回车 = 1]:%s ", ui_c(UI_DIM), ui_c(UI_RST));
        fflush(stdout);

        if (!fgets(line, sizeof line, stdin)) {
            printf("\n");
            return 0;
        }

        char c = line[0];

        if (c == '\0' || c == '\n' || c == '1' || c == 'i') {
            cmd_info();
        } else if (c == '2' || c == 'v') {
            printf("  nativetool %s (%s) · 本体\n", NT_VERSION, NT_ABI);
        } else if (c == '3' || c == 'h') {
            usage();
        } else if (c == '0' || c == 'q' || c == 'Q') {
            return 0;
        } else {
            printf("  %s只能输入 0-3%s\n", ui_c(UI_RED), ui_c(UI_RST));
        }
    }
}

int main(int argc, char **argv)
{
    if (argc > 0 && argv[0] && argv[0][0])
        g_self = argv[0];

    if (argc < 2) {
        if (!isatty(STDIN_FILENO)) {
            cmd_info();
            return 0;
        }
        return cmd_menu();
    }

    const char *cmd = argv[1];

    if (!strcmp(cmd, "info")) {
        cmd_info();
        return 0;
    }
    if (!strcmp(cmd, "cat")) {
        if (argc < 3) {
            fprintf(stderr, "%s: cat: 缺少文件参数\n", g_self);
            return 2;
        }
        return cmd_cat(argv[2]);
    }
    if (!strcmp(cmd, "ls"))
        return cmd_ls(argc > 2 ? argv[2] : ".");
    if (!strcmp(cmd, "sleep")) {
        if (argc < 3) {
            fprintf(stderr, "%s: sleep: 缺少秒数\n", g_self);
            return 2;
        }
        return cmd_sleep(argv[2]);
    }
    if (!strcmp(cmd, "version") || !strcmp(cmd, "-v") || !strcmp(cmd, "--version")) {
        printf("nativetool %s (%s) · 本体\n", NT_VERSION, NT_ABI);
        return 0;
    }
    if (!strcmp(cmd, "help") || !strcmp(cmd, "-h") || !strcmp(cmd, "--help")) {
        usage();
        return 0;
    }

    fprintf(stderr, "%s: 未知命令: %s（用 help 看用法）\n", g_self, cmd);
    return 2;
}
