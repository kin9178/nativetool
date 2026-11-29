/*
 * nativetool 引导器（launcher）
 *
 * 它只做四件事：
 *   1. 取清单，看看本体该是哪个版本
 *   2. 本体缺失或落后 → 下载、校验 sha256、原子替换到 nativetool-payload
 *   3. 顺手看看引导器自己有没有新版本（新版本下次启动生效）
 *   4. exec 本体，把参数原样传过去
 *
 * 这样"发行文件"和"更新逻辑"分开了：本体只有十几 KB，改功能不用重新发引导器。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>

#include "version.h"
#include "updater.h"

#define NT_LAUNCHER_VERSION "1.0.0"
#define NT_PAYLOAD_NAME     "nativetool-payload"

static const char *g_prog = "nativetool";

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

/* 把清单里 <prefix><abi> 指向的文件装到 dest。返回 0 成功。 */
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

/* 保证本体可用。返回 0 表示有可执行的本体。 */
static int ensure_payload(const char *payload, const char *pver, int force)
{
    int exists = file_exists(payload);
    const char *mu = nt_manifest_url();

    if (!mu) {
        if (!exists)
            fprintf(stderr, "%s: 没有清单地址，也没有本地本体\n", g_prog);
        return exists ? 0 : -1;
    }

    char *mb = nt_fetch_text(mu);
    if (!mb) {
        if (!exists) {
            fprintf(stderr, "%s: 取不到清单 %s\n", g_prog, mu);
            fprintf(stderr, "  没网或被墙的话：先让 nativetool 进菜单按 4 换镜像，\n");
            fprintf(stderr, "  或者临时用 NATIVETOOL_MANIFEST=<清单地址> 覆盖。\n");
        }
        return exists ? 0 : -1;
    }

    char want[64] = "", have[64] = "0.0.0";

    nt_manifest_get(mb, "payload.version", want, sizeof want);
    if (exists)
        read_version(pver, have, sizeof have);

    int need = force || !exists || (want[0] && nt_cmp_version(want, have) > 0);

    if (need) {
        printf("  本体%s（本地 %s → 清单 %s）\n",
               exists ? "有新版本" : "还没装", have, want[0] ? want : "?");

        if (update_file(mb, "payload.", payload, want, "本体") != 0) {
            fprintf(stderr, "%s: 本体更新失败%s\n", g_prog,
                    exists ? "，继续用旧的" : "");
            free(mb);
            return exists ? 0 : -1;
        }
        if (want[0])
            write_version(pver, want);
        printf("  本体已就绪: %s\n", want[0] ? want : "?");
    }

    /* 引导器自己的更新：失败不影响这次启动 */
    char lwant[64] = "";

    nt_manifest_get(mb, "launcher.version", lwant, sizeof lwant);
    if (lwant[0] && nt_cmp_version(lwant, NT_LAUNCHER_VERSION) > 0) {
        char self[1024];

        if (nt_self_path(self, sizeof self) == 0 && file_exists(self)) {
            printf("  引导器有新版本 %s（下载中，下次启动生效）\n", lwant);
            if (update_file(mb, "launcher.", self, lwant, "引导器") != 0)
                fprintf(stderr, "%s: 引导器更新失败，忽略\n", g_prog);
        }
    }

    free(mb);
    return 0;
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

    char payload[1300], pver[1300];
    snprintf(payload, sizeof payload, "%s/%s", dir, NT_PAYLOAD_NAME);
    snprintf(pver, sizeof pver, "%s/nativetool.payload.version", dir);

    int force = 0, only_update = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--update"))
            only_update = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V")) {
            char have[64] = "未安装";

            read_version(pver, have, sizeof have);
            printf("%s %s（引导器）\n", g_prog, NT_LAUNCHER_VERSION);
            printf("  本体: %s\n", have);
            printf("  本体路径: %s\n", payload);
            printf("  ABI: %s\n", NT_ABI);
            return 0;
        }
    }

    if (ensure_payload(payload, pver, force) != 0) {
        fprintf(stderr, "%s: 没有可运行的本体，也没能下载到\n", g_prog);
        return 1;
    }

    if (only_update)
        return 0;

    char **nargv = calloc((size_t)argc + 1, sizeof(char *));
    if (!nargv) {
        fprintf(stderr, "%s: 内存不足\n", g_prog);
        return 1;
    }
    nargv[0] = payload;
    for (int i = 1; i < argc; i++)
        nargv[i] = argv[i];
    nargv[argc] = NULL;

    execv(payload, nargv);

    fprintf(stderr, "%s: 启动本体失败: %s\n", g_prog, strerror(errno));
    free(nargv);
    return 1;
}
