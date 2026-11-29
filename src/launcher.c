/*
 * nativetool 引导器（launcher）
 *
 * 本体以「加密文件」的形式留在磁盘上，只有引导器能解开：
 *
 *   .nativetool/nativetool-payload   AES-256-CBC 密文（前 16 字节 IV）
 *   .nativetool/payload.version      密文对应的版本号
 *
 * 启动流程：
 *   取清单 → 本地密文版本旧/没有就下载新密文（校验 sha256）→ 读密文
 *   → 在内存里解密（密钥编在引导器里）→ 校验 ELF 头 → memfd 执行
 *
 * 磁盘上从头到尾没有明文本体，直接拿这个文件去执行只会得到一堆乱码。
 * 想连密文都不留，用 --cloud：每次从云端下载到内存，解完直接跑。
 *
 * 唯一还会写盘的地方：引导器给自己升级（替换正在跑的 nativetool，下次生效）。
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

#define NT_LAUNCHER_VERSION "1.6.1"
#define NT_PAYLOAD_NAME     "nativetool-payload"

static const char *g_prog = "nativetool";

static char g_state[1200];
static char g_payload[1400];
static char g_pver[1400];
static char g_notice[1440];
static char g_minver[1440];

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
    snprintf(g_payload, sizeof g_payload, "%s/%s", g_state, NT_PAYLOAD_NAME);
    snprintf(g_pver, sizeof g_pver, "%s/payload.version", g_state);
    snprintf(g_notice, sizeof g_notice, "%s/notice.txt", g_state);
    snprintf(g_minver, sizeof g_minver, "%s/min.version", g_state);
}

/* ------------------------------------------------------------------ */

/* 清单里本体的地址：优先密文本体，没有就退回明文 */
/* 读一个文本文件的第一行（去掉换行） */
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

static int payload_src(const char *mb, char *url, size_t un, char *sha, size_t sn)
{
    char key[160];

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

/* 密文文件里是不是 ELF（明文兜底时用得上） */
static int looks_like_elf(const unsigned char *p, size_t n)
{
    return n >= 4 && p[0] == 0x7f && p[1] == 'E' && p[2] == 'L' && p[3] == 'F';
}

/* 把下载/读到的字节变成可执行的明文：是密文就解密，是明文就直用 */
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

/* 下载密文到 dest（不校验 ELF，密文当然不是 ELF） */
static int download_blob(const char *url, const char *dest, const char *sha,
                         const char *label)
{
    char tmp[1400];

    snprintf(tmp, sizeof tmp, "%s.new.%d", dest, (int)getpid());

    printf("  下载%s ...\n", label);
    fflush(stdout);

    if (nt_download_verify_raw(url, tmp, sha) != 0) {
        unlink(tmp);
        return -1;
    }
    if (chmod(tmp, 0600) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dest) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* 引导器自己的更新：失败不影响这次启动 */
static void self_update(const char *mb)
{
    char lwant[64] = "", key[160], url[2048] = "", sha[160] = "";

    nt_manifest_get(mb, "launcher.version", lwant, sizeof lwant);
    if (!lwant[0] || nt_cmp_version(lwant, NT_LAUNCHER_VERSION) <= 0)
        return;

    snprintf(key, sizeof key, "launcher.%s.url", NT_ABI);
    nt_manifest_get(mb, key, url, sizeof url);
    snprintf(key, sizeof key, "launcher.%s.sha256", NT_ABI);
    nt_manifest_get(mb, key, sha, sizeof sha);
    if (!url[0])
        return;

    nt_apply_mirror(url, sizeof url);

    char self[1024];
    if (nt_self_path(self, sizeof self) != 0 || !file_exists(self))
        return;

    char tmp[1400];
    snprintf(tmp, sizeof tmp, "%s.new.%d", self, (int)getpid());

    printf("  引导器有新版本 %s（下载中，下次启动生效）\n", lwant);
    if (nt_download_verify(url, tmp, sha) != 0) {
        unlink(tmp);
        fprintf(stderr, "%s: 引导器更新失败，忽略\n", g_prog);
        return;
    }
    if (chmod(tmp, 0755) != 0 || rename(tmp, self) != 0) {
        unlink(tmp);
        fprintf(stderr, "%s: 引导器更新失败，忽略\n", g_prog);
    }
}

/* 本地文件是不是明文 ELF（老版本留下的），是的话要换成密文 */
static int disk_is_plaintext(void)
{
    unsigned char h[4];
    int fd = open(g_payload, O_RDONLY);

    if (fd < 0)
        return 0;
    ssize_t r = read(fd, h, 4);
    close(fd);
    return r == 4 && looks_like_elf(h, 4);
}

/* 磁盘上的密文本体：版本对得上就用 */
static int load_from_disk(char *want, size_t wn, unsigned char **buf, size_t *len)
{
    char have[64] = "";

    read_version(g_pver, have, sizeof have);
    if (!have[0] || nt_cmp_version(want, have) > 0)
        return -1;
    if (!file_exists(g_payload))
        return -1;

    int fd = open(g_payload, O_RDONLY);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > (64 << 20)) {
        close(fd);
        return -1;
    }

    unsigned char *raw = malloc((size_t)st.st_size);
    if (!raw) {
        close(fd);
        return -1;
    }

    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, raw + got, (size_t)st.st_size - got);
        if (r <= 0) {
            free(raw);
            close(fd);
            return -1;
        }
        got += (size_t)r;
    }
    close(fd);

    int rc = decode(raw, got, buf, len);
    free(raw);
    return rc;
}

/* 下载到内存并解密成可执行明文（云模式） */
static int load_from_mem(const char *url, const char *sha,
                         unsigned char **buf, size_t *len)
{
    unsigned char *raw = NULL;
    size_t rawlen = 0;

    if (nt_download_to_mem(url, sha, &raw, &rawlen) != 0)
        return -1;

    int rc = decode(raw, rawlen, buf, len);
    free(raw);
    return rc;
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

/* 启动前打一次公告；取不到就用上次缓存 */
static void show_notice(void)
{
    char *txt = NULL;
    int cached = 0;

    if (getenv("NT_NO_NOTICE"))
        return;

    txt = nt_fetch_notice();
    if (txt && !*txt) {
        free(txt);
        txt = NULL;
    }

    if (!txt && file_exists(g_notice)) {
        FILE *f = fopen(g_notice, "rb");
        if (f) {
            char buf[4096];
            size_t n = fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
            buf[n] = 0;
            txt = strdup(buf);
            if (txt)
                cached = 1;
        }
    }

    if (!txt)
        return;

    if (!cached) {
        FILE *f = fopen(g_notice, "wb");
        if (f) {
            fwrite(txt, 1, strlen(txt), f);
            fclose(f);
            chmod(g_notice, 0600);
        }
    }
    if (file_exists(g_notice))
        setenv("NATIVETOOL_NOTICE", g_notice, 1);

    printf("\n┌─ 公告%s\n", cached ? "（离线缓存）" : "");
    for (const char *p2 = txt; *p2; ) {
        const char *nl = strchr(p2, '\n');
        int n = nl ? (int)(nl - p2) : (int)strlen(p2);
        printf("│ %.*s\n", n, p2);
        if (!nl)
            break;
        p2 = nl + 1;
    }
    printf("└─\n");
    fflush(stdout);
    free(txt);
}

static void print_version(int mode)
{
    char have[64] = "（无）";

    read_version(g_pver, have, sizeof have);

    printf("%s %s（引导器）\n", g_prog, NT_LAUNCHER_VERSION);
    printf("  模式  : %s\n", mode == NT_MODE_CLOUD ? "云（不落地）" : "加密缓存");
    printf("  本体  : %s\n", have);
    printf("  密文  : %s\n", g_payload);
    printf("  ABI   : %s\n", NT_ABI);
}

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 不带参数时的入口菜单：所有功能都能用数字键走到                        */

static int launcher_menu(int mode)
{
    char line[80];

    for (;;) {
        char have[64] = "", cmin[64] = "";

        read_version(g_pver, have, sizeof have);
        read_one_line(g_minver, cmin, sizeof cmin);

        printf("\n   nativetool\n");
        printf("  ──────────────────────────────\n");
        printf("   引导器  %s\n", NT_LAUNCHER_VERSION);
        printf("   本体    %s\n", have[0] ? have : "（未安装）");
        printf("   模式    %s\n", mode == NT_MODE_CLOUD ? "云（不落地）" : "加密缓存");
        if (cmin[0])
            printf("   最低    %s\n", cmin);
        printf("\n");
        printf("   1  启动（先检查更新，再运行本体）\n");
        printf("   2  只更新，不启动\n");
        printf("   3  选择下载节点（带测速）\n");
        printf("   4  版本信息\n");
        printf("   0  退出\n");
        printf("   选择: ");
        fflush(stdout);

        if (!fgets(line, sizeof line, stdin))
            return -1;

        switch (line[0]) {
        case '0':
        case 'q':
            return -1;
        case '\n':
        case '1':
            return 1;
        case '2':
            return 2;
        case '3':
            nt_cmd_nodes();
            break;
        case '4':
            print_version(mode);
            break;
        default:
            printf("   只能输入 0-4。\n");
        }
    }
}

int main(int argc, char **argv)
{
    updater_set_prog(g_prog);

    char dir[1024];
    if (dir_of_self(dir, sizeof dir) != 0) {
        fprintf(stderr, "%s: 找不到自己的路径\n", g_prog);
        return 1;
    }
    setup_paths(dir);

    int force = 0, only_update = 0, show_ver = 0, show_nodes = 0, mode_override = -1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--update"))
            only_update = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--cloud"))
            mode_override = NT_MODE_CLOUD;
        else if (!strcmp(argv[i], "--disk"))
            mode_override = NT_MODE_ENCRYPTED;
        else if (!strcmp(argv[i], "--nodes") || !strcmp(argv[i], "-N"))
            show_nodes = 1;
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V"))
            show_ver = 1;
    }

    int mode = mode_override >= 0 ? mode_override : nt_conf_mode();
    if (mode != NT_MODE_CLOUD)
        mode = NT_MODE_ENCRYPTED;

    if (argc == 1 && isatty(STDIN_FILENO)) {
        int act = launcher_menu(mode);
        if (act < 0)
            return 0;
        if (act == 2)
            only_update = 1;
    }

    if (show_nodes)
        return nt_cmd_nodes();

    if (show_ver) {
        print_version(mode);
        return 0;
    }

    const char *mu = nt_manifest_url();
    char *mb = mu ? nt_fetch_text(mu) : NULL;

    if (!mb) {
        /* 断网：本地密文够用就先用着 */
        char want[64] = "", have[64] = "";
        unsigned char *buf = NULL;
        size_t len = 0;

        read_version(g_pver, have, sizeof have);
        snprintf(want, sizeof want, "%s", have);

        char cmin[64] = "";
        read_one_line(g_minver, cmin, sizeof cmin);
        if (cmin[0] && have[0] && nt_cmp_version(have, cmin) < 0) {
            fprintf(stderr, "%s: 当前 %s 低于最低可运行版本 %s，必须联网更新后才能运行\n",
                    g_prog, have, cmin);
            return 1;
        }

        if (mode != NT_MODE_CLOUD && have[0] &&
            load_from_disk(want, sizeof want, &buf, &len) == 0) {
            fprintf(stderr, "%s: 取不到清单，用本地密文本体继续\n", g_prog);
            char **nargv = build_argv(argc, argv);
            if (nargv) {
                exec_mem(buf, len, nargv);
                free(nargv);
            }
            free(buf);
        }

        fprintf(stderr, "%s: 取不到清单 %s\n", g_prog, mu ? mu : "(未配置)");
        fprintf(stderr, "  没网或被墙的话：nativetool --nodes 换个节点（带测速），\n");
        fprintf(stderr, "  或者临时用 NATIVETOOL_MANIFEST=<清单地址> 覆盖。\n");
        return 1;
    }

    self_update(mb);

    char want[64] = "", url[2048] = "", sha[160] = "";
    nt_manifest_get(mb, "payload.version", want, sizeof want);

    /* ---- 强制更新策略 ---- */
    char minv[64] = "", fstr[16] = "", have0[64] = "";
    int enforce = 0;

    nt_manifest_get(mb, "min.version", minv, sizeof minv);
    nt_manifest_get(mb, "force", fstr, sizeof fstr);
    read_version(g_pver, have0, sizeof have0);

    if (minv[0]) {
        FILE *mf = fopen(g_minver, "wb");
        if (mf) {
            fwrite(minv, 1, strlen(minv), mf);
            fclose(mf);
        }
    } else {
        read_one_line(g_minver, minv, sizeof minv);
    }

    if (minv[0] && have0[0] && nt_cmp_version(have0, minv) < 0) {
        printf("  强制更新：本地 %s 低于最低可运行版本 %s\n", have0, minv);
        enforce = 1;
    }
    if (fstr[0] == '1' && have0[0] && want[0] &&
        nt_cmp_version(have0, want) < 0) {
        printf("  强制更新：更新源要求本次必须升到 %s\n", want);
        enforce = 1;
    }

    if (payload_src(mb, url, sizeof url, sha, sizeof sha) != 0) {
        free(mb);
        fprintf(stderr, "%s: 清单里没有本体的地址\n", g_prog);
        return 1;
    }

    unsigned char *buf = NULL;
    size_t len = 0;
    int have = 0;

    /* ---- 1. 本地密文：版本够新就直接用 ---- */
    if (mode != NT_MODE_CLOUD && !force && !enforce) {
        char have_ver[64] = "";

        read_version(g_pver, have_ver, sizeof have_ver);
        if (have_ver[0] && nt_cmp_version(want, have_ver) <= 0 &&
            file_exists(g_payload) && !disk_is_plaintext() &&
            load_from_disk(want, sizeof want, &buf, &len) == 0) {
            have = 1;
        }
    }

    /* ---- 2. 下载（云模式只进内存，缓存模式写密文文件）---- */
    if (!have) {
        if (mode == NT_MODE_CLOUD) {
            printf("  云取本体 %s（不落地）...\n", want[0] ? want : "?");
            fflush(stdout);
            if (load_from_mem(url, sha, &buf, &len) != 0) {
                free(mb);
                fprintf(stderr, "%s: 云端本体下载/解密失败%s\n", g_prog,
                        enforce ? "（强制更新，不能跳过）" : "");
                return 1;
            }
            have = 1;
        } else {
            if (mkdir_p(g_state) != 0) {
                fprintf(stderr, "%s: 建不了 %s，改用云模式\n", g_prog, g_state);
                mode = NT_MODE_CLOUD;
            } else {
                if (download_blob(url, g_payload, sha, "本体") == 0) {
                    if (want[0])
                        write_version(g_pver, want);
                    if (load_from_disk(want, sizeof want, &buf, &len) == 0)
                        have = 1;
                    else
                        fprintf(stderr, "%s: 本地密文解不开，改用云模式\n", g_prog);
                } else if (enforce) {
                    free(mb);
                    fprintf(stderr, "%s: 强制更新失败，下载不了本体 %s\n",
                            g_prog, want[0] ? want : "?");
                    fprintf(stderr, "  这个版本已被淘汰，必须先联网更新。\n");
                    return 1;
                } else {
                    fprintf(stderr, "%s: 下载失败，改用云模式\n", g_prog);
                }
                if (!have) {
                    mode = NT_MODE_CLOUD;
                    printf("  云取本体 %s（不落地）...\n", want[0] ? want : "?");
                    if (load_from_mem(url, sha, &buf, &len) != 0) {
                        free(mb);
                        fprintf(stderr, "%s: 云端本体下载/解密失败%s\n", g_prog,
                                enforce ? "（强制更新，不能跳过）" : "");
                        return 1;
                    }
                    have = 1;
                }
            }
        }
    }
    free(mb);

    if (!have) {
        fprintf(stderr, "%s: 没有可运行的本体\n", g_prog);
        return 1;
    }

    if (only_update) {
        printf("  本体 %s 已就绪（模式: %s）\n",
               want[0] ? want : "?",
               mode == NT_MODE_CLOUD ? "云" : "加密缓存");
        free(buf);
        return 0;
    }

    show_notice();

    char **nargv = build_argv(argc, argv);
    if (!nargv) {
        fprintf(stderr, "%s: 内存不足\n", g_prog);
        free(buf);
        return 1;
    }

    exec_mem(buf, len, nargv);

    fprintf(stderr, "%s: 启动本体失败\n", g_prog);
    free(nargv);
    free(buf);
    return 1;
}
