/*
 * nativetool 引导器（launcher）
 *
 * 默认「云模式」：本体不在磁盘上落地。每次启动取清单 → 把本体整段下载到内存
 * → 校验 sha256 → 塞进 memfd 直接执行。跑完进程一退，内存一扔，文件系统上
 * 什么都不留（只有引导器自己那一个文件）。
 *
 * 嫌每次下载 11 KB 慢，就开「缓存模式」：本体放在 <程序目录>/.nativetool/payload，
 * 清单版本变了才重下。两种模式共用同一个清单。
 *
 * 唯一还会写盘的两处：
 *   - 引导器自己的新版本（替换掉正在跑的 nativetool，下次启动生效）
 *   - 缓存模式下的 .nativetool/ 目录
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#include "version.h"
#include "updater.h"

#define NT_LAUNCHER_VERSION "1.1.0"
#define NT_PAYLOAD_NAME     "nativetool-payload"

static const char *g_prog = "nativetool";

static char g_state[1200];
static char g_payload[1400];
static char g_pver[1400];

/* ------------------------------------------------------------------ */

static int file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int read_version(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "r");

    if (!f)
        return -1;
    if (!fgets(out, (int)n, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
    return 0;
}

static int write_version(const char *path, const char *v)
{
    FILE *f = fopen(path, "w");

    if (!f)
        return -1;
    fprintf(f, "%s\n", v);
    fclose(f);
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

static int dir_of_self(char *dir, size_t n)
{
    char self[1024];

    if (nt_self_path(self, sizeof self) != 0)
        return -1;

    char *slash = strrchr(self, '/');
    if (!slash) {
        snprintf(dir, n, ".");
        return 0;
    }
    *slash = '\0';
    snprintf(dir, n, "%s", self);
    return 0;
}

static void setup_paths(const char *dir)
{
    snprintf(g_state, sizeof g_state, "%s/" NT_STATE_DIR, dir);
    snprintf(g_payload, sizeof g_payload, "%s/" NT_PAYLOAD_NAME, g_state);
    snprintf(g_pver, sizeof g_pver, "%s/payload.version", g_state);
}

/* ------------------------------------------------------------------ */

/* 把清单里 <prefix><abi> 指向的文件装到 dest（缓存模式 / 引导器自更新用）。 */
static int update_file(const char *mb, const char *prefix, const char *dest,
                       const char *want_ver, const char *label)
{
    char key[160], url[2048] = "", sha[160] = "";

    snprintf(key, sizeof key, "%s%s.url", prefix, NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "%s%s.sha256", prefix, NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);

    if (!url[0]) {
        fprintf(stderr, "%s: 清单里没有 %s%s 的地址\n", g_prog, prefix, NT_ABI);
        return -1;
    }
    nt_apply_mirror(url, sizeof url);

    char tmp[1400];
    snprintf(tmp, sizeof tmp, "%s.new.%d", dest, (int)getpid());

    printf("  下载%s %s ...\n", label, want_ver);
    fflush(stdout);

    if (nt_download_verify(url, tmp, sha) != 0) {
        unlink(tmp);
        return -1;
    }
    if (chmod(tmp, 0755) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dest) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* 把本体整段取到内存里（云模式）。成功返回 0，并把版本号写进 ver。 */
static int fetch_payload_mem(const char *mb, unsigned char **buf, size_t *len,
                             char *ver, size_t vn)
{
    char key[160], url[2048] = "", sha[160] = "";

    nt_manifest_get(mb, "payload.version", ver, vn);

    snprintf(key, sizeof key, "payload.%s.url", NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "payload.%s.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);

    if (!url[0]) {
        fprintf(stderr, "%s: 清单里没有 payload.%s 的地址\n", g_prog, NT_ABI);
        return -1;
    }
    nt_apply_mirror(url, sizeof url);

    printf("  云取本体 %s（不落地）...\n", ver[0] ? ver : "?");
    fflush(stdout);

    return nt_download_to_mem(url, sha, buf, len) == NT_DL_OK ? 0 : -1;
}

/* 内存里的 ELF 直接执行：memfd + /proc/self/fd/N */
static int exec_mem(const unsigned char *buf, size_t len, char **argv)
{
    long fd = syscall(SYS_memfd_create, "nativetool-payload", 0);

    if (fd < 0) {
        fprintf(stderr, "%s: memfd_create 失败: %s\n", g_prog, strerror(errno));
        return -1;
    }

    size_t off = 0;
    while (off < len) {
        ssize_t w = write((int)fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close((int)fd);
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

    fprintf(stderr, "%s: 内存执行被拦: %s\n", g_prog, strerror(errno));
    close((int)fd);
    return -1;
}

/* 缓存模式：把本体放到 .nativetool/payload 并记下版本号 */
static int ensure_cache(const char *mb, int force)
{
    int exists = file_exists(g_payload);
    char want[64] = "", have[64] = "0.0.0";

    nt_manifest_get(mb, "payload.version", want, sizeof want);
    if (exists)
        read_version(g_pver, have, sizeof have);

    int need = force || !exists || (want[0] && nt_cmp_version(want, have) > 0);

    if (!need)
        return 0;

    printf("  缓存本体%s（%s → %s）\n",
           exists ? "有新版本" : "还没装", have, want[0] ? want : "?");

    if (mkdir_p(g_state) != 0) {
        fprintf(stderr, "%s: 建不了 %s\n", g_prog, g_state);
        return -1;
    }
    if (update_file(mb, "payload.", g_payload, want, "本体") != 0) {
        fprintf(stderr, "%s: 本体更新失败%s\n", g_prog, exists ? "，继续用旧的" : "");
        return exists ? 0 : -1;
    }
    if (want[0])
        write_version(g_pver, want);
    return 0;
}

/* 引导器自己的更新：失败不影响这次启动 */
static void self_update(const char *mb)
{
    char lwant[64] = "";

    nt_manifest_get(mb, "launcher.version", lwant, sizeof lwant);
    if (!lwant[0] || nt_cmp_version(lwant, NT_LAUNCHER_VERSION) <= 0)
        return;

    char self[1024];
    if (nt_self_path(self, sizeof self) != 0 || !file_exists(self))
        return;

    printf("  引导器有新版本 %s（下载中，下次启动生效）\n", lwant);
    if (update_file(mb, "launcher.", self, lwant, "引导器") != 0)
        fprintf(stderr, "%s: 引导器更新失败，忽略\n", g_prog);
}

static void print_version(int mode)
{
    char have[64] = "（无，云模式不落地）";

    if (mode == NT_MODE_CACHE)
        read_version(g_pver, have, sizeof have);

    printf("%s %s（引导器）\n", g_prog, NT_LAUNCHER_VERSION);
    printf("  模式: %s\n", mode == NT_MODE_CACHE ? "缓存" : "云");
    printf("  本体: %s\n", have);
    printf("  ABI : %s\n", NT_ABI);
    if (mode == NT_MODE_CACHE)
        printf("  目录: %s\n", g_state);
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    updater_set_prog(g_prog);

    char dir[1024];
    if (dir_of_self(dir, sizeof dir) != 0) {
        fprintf(stderr, "%s: 找不到自己的路径\n", g_prog);
        return 1;
    }
    setup_paths(dir);

    int force = 0, only_update = 0, show_ver = 0, mode_override = -1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--update"))
            only_update = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--cache"))
            mode_override = NT_MODE_CACHE;
        else if (!strcmp(argv[i], "--cloud"))
            mode_override = NT_MODE_CLOUD;
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V"))
            show_ver = 1;
    }

    int mode = mode_override >= 0 ? mode_override : nt_conf_mode();

    if (show_ver) {
        print_version(mode);
        return 0;
    }

    const char *mu = nt_manifest_url();
    char *mb = mu ? nt_fetch_text(mu) : NULL;

    if (!mb) {
        if (mode == NT_MODE_CACHE && file_exists(g_payload)) {
            fprintf(stderr, "%s: 取不到清单，用缓存的本体继续\n", g_prog);
        } else {
            fprintf(stderr, "%s: 取不到清单 %s\n", g_prog, mu ? mu : "(未配置)");
            fprintf(stderr, "  没网或被墙的话：先让 nativetool 进菜单按 4 换镜像，\n");
            fprintf(stderr, "  或者临时用 NATIVETOOL_MANIFEST=<清单地址> 覆盖。\n");
            return 1;
        }
    }

    if (mb) {
        self_update(mb);

        if (only_update && mode == NT_MODE_CLOUD) {
            unsigned char *buf = NULL;
            size_t len = 0;
            char ver[64] = "";

            if (fetch_payload_mem(mb, &buf, &len, ver, sizeof ver) != 0) {
                free(mb);
                return 1;
            }
            printf("  云端本体 %s 可用（%zu 字节），云模式不落地\n", ver, len);
            free(buf);
            free(mb);
            return 0;
        }
    }

    /* ---- 云模式：能跑内存版就跑内存版 ---- */
    if (mb && mode == NT_MODE_CLOUD) {
        unsigned char *buf = NULL;
        size_t len = 0;
        char ver[64] = "";

        if (fetch_payload_mem(mb, &buf, &len, ver, sizeof ver) == 0) {
            char **nargv = calloc((size_t)argc + 2, sizeof(char *));
            if (nargv) {
                nargv[0] = "nativetool-payload";
                for (int i = 1; i < argc; i++)
                    nargv[i] = argv[i];
                nargv[argc] = NULL;

                exec_mem(buf, len, nargv);
                free(nargv);
            }
            free(buf);
            fprintf(stderr, "%s: 改用缓存模式\n", g_prog);
        } else {
            fprintf(stderr, "%s: 云模式取不到本体，改用缓存模式\n", g_prog);
        }
        mode = NT_MODE_CACHE;
    }

    /* ---- 缓存模式 ---- */
    if (mb) {
        if (ensure_cache(mb, force) != 0 || !file_exists(g_payload)) {
            free(mb);
            fprintf(stderr, "%s: 没有可运行的本体\n", g_prog);
            return 1;
        }
    } else if (!file_exists(g_payload)) {
        fprintf(stderr, "%s: 没有可运行的本体\n", g_prog);
        return 1;
    }
    free(mb);

    if (only_update)
        return 0;

    char **nargv = calloc((size_t)argc + 1, sizeof(char *));
    if (!nargv) {
        fprintf(stderr, "%s: 内存不足\n", g_prog);
        return 1;
    }
    nargv[0] = g_payload;
    for (int i = 1; i < argc; i++)
        nargv[i] = argv[i];
    nargv[argc] = NULL;

    execv(g_payload, nargv);

    fprintf(stderr, "%s: 启动本体失败: %s\n", g_prog, strerror(errno));
    free(nargv);
    return 1;
}
