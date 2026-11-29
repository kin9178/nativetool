/*
 * util.c —— 版本比较、SHA-256、ELF 检查、原子写、exec
 */
#define _GNU_SOURCE

#include "util.h"
#include "version.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>
#include <sys/syscall.h>

#include "mbedtls/sha256.h"

#ifndef SYS_memfd_create
# if defined(__aarch64__)
#  define SYS_memfd_create 279
# elif defined(__arm__)
#  define SYS_memfd_create 385
# elif defined(__x86_64__)
#  define SYS_memfd_create 319
# else
#  define SYS_memfd_create 356
# endif
#endif

int nt_cmp_version(const char *a, const char *b)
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

void nt_sha256_hex(const unsigned char *p, size_t n, char out[65])
{
    static const char *hx = "0123456789abcdef";
    unsigned char d[32];

    mbedtls_sha256(p, n, d, 0);
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hx[d[i] >> 4];
        out[i * 2 + 1] = hx[d[i] & 0xf];
    }
    out[64] = '\0';
}

int nt_sha256_file(const char *path, char out[65])
{
    unsigned char buf[65536];
    mbedtls_sha256_context ctx;
    unsigned char d[32];

    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    for (;;) {
        ssize_t got = read(fd, buf, sizeof buf);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            mbedtls_sha256_free(&ctx);
            close(fd);
            return -1;
        }
        if (got == 0)
            break;
        mbedtls_sha256_update(&ctx, buf, (size_t)got);
    }

    close(fd);
    mbedtls_sha256_finish(&ctx, d);
    mbedtls_sha256_free(&ctx);

    static const char *hx = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hx[d[i] >> 4];
        out[i * 2 + 1] = hx[d[i] & 0xf];
    }
    out[64] = '\0';
    return 0;
}

int nt_check_elf(const char *path, int verbose)
{
    static const struct { const char *abi; unsigned machine; } map[] = {
        { "arm64-v8a", 183 }, { "armeabi-v7a", 40 }, { "x86_64", 62 },
        { "x86", 3 }, { "riscv64", 243 },
    };

    unsigned char h[20];
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (verbose)
            printf("   打不开 %s: %s\n", path, strerror(errno));
        return -1;
    }
    ssize_t n = read(fd, h, sizeof h);
    close(fd);

    if (n < 20) {
        if (verbose)
            printf("   文件太短（%ld 字节），不是可执行文件\n", (long)n);
        return -1;
    }
    if (memcmp(h, "\x7f" "ELF", 4) != 0) {
        if (verbose)
            printf("   不是 ELF（开头 %02x %02x %02x %02x）\n",
                   h[0], h[1], h[2], h[3]);
        return -1;
    }

    unsigned machine = (unsigned)h[18] | ((unsigned)h[19] << 8);
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (!strcmp(map[i].abi, NT_ABI)) {
            if (machine != map[i].machine) {
                if (verbose)
                    printf("   ELF 架构不对（期望 %s，machine=%u）\n", NT_ABI, machine);
                return -1;
            }
            return 0;
        }
    }
    return 0;
}

int nt_self_path(char *buf, size_t n)
{
    ssize_t r = readlink("/proc/self/exe", buf, n - 1);
    if (r < 0)
        return -1;
    buf[r] = '\0';
    return 0;
}

int nt_write_file_atomic(const char *dest, const void *data, size_t len, int mode)
{
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", dest, (int)getpid());

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)mode);
    if (fd < 0) {
        printf("   写不了 %s: %s\n", tmp, strerror(errno));
        return -1;
    }

    const unsigned char *p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            printf("   写入失败: %s\n", strerror(errno));
            close(fd);
            unlink(tmp);
            return -1;
        }
        p += w;
        left -= (size_t)w;
    }

    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dest) != 0) {
        printf("   改名失败 %s -> %s: %s\n", tmp, dest, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

unsigned char *nt_read_file(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;

    size_t cap = 1 << 20, n = 0;
    unsigned char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }

    for (;;) {
        if (n == cap) {
            size_t ncap = cap * 2;
            unsigned char *nb = realloc(buf, ncap);
            if (!nb) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        ssize_t got = read(fd, buf + n, cap - n);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (got == 0)
            break;
        n += (size_t)got;
    }
    close(fd);
    *len = n;
    return buf;
}

int nt_exec_file(const char *path, char *const argv[])
{
    execv(path, argv);
    return -1;
}

int nt_exec_mem(const unsigned char *data, size_t len, const char *tmpdir,
                char *const argv[])
{
    int fd = (int)syscall(SYS_memfd_create, "nativetool-payload", 0);
    if (fd >= 0) {
        const unsigned char *p = data;
        size_t left = len;
        while (left > 0) {
            ssize_t w = write(fd, p, left);
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            p += w;
            left -= (size_t)w;
        }
        if (left == 0) {
            lseek(fd, 0, SEEK_SET);
            char path[64];
            snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
            execv(path, argv);
        }
        close(fd);
    }

    /* memfd 被 SELinux 拦了：只能落到临时文件再 exec */
    if (!tmpdir || !*tmpdir)
        return -1;

    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s/run.%d", tmpdir, (int)getpid());
    if (nt_write_file_atomic(tmp, data, len, 0700) != 0)
        return -1;

    execv(tmp, argv);
    unlink(tmp);
    return -1;
}
