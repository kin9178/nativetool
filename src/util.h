/*
 * util.h —— 跟网络、界面都无关的小工具
 *
 * 版本比较、SHA-256、ELF 头检查、自身路径、原子写文件、exec（含 memfd）。
 */
#ifndef NT_UTIL_H
#define NT_UTIL_H

#include <stddef.h>

/* 语义化版本比较：返回 <0 / 0 / >0 */
int nt_cmp_version(const char *a, const char *b);

/* 把这段字节算成 64 位小写十六进制（out 至少 65 字节） */
void nt_sha256_hex(const unsigned char *p, size_t n, char out[65]);

/* 算文件的 SHA-256；文件打不开返回 -1 */
int nt_sha256_file(const char *path, char out[65]);

/* 检查是不是本机 ABI 的 ELF；verbose 时失败会打印原因 */
int nt_check_elf(const char *path, int verbose);

/* /proc/self/exe 的路径 */
int nt_self_path(char *buf, size_t n);

/* 写 tmp → fsync → rename，失败自动清理 */
int nt_write_file_atomic(const char *dest, const void *data, size_t len, int mode);

/* 整份读进内存（malloc，调用方 free） */
unsigned char *nt_read_file(const char *path, size_t *len);

/* execv；返回即失败，errno 留给调用方 */
int nt_exec_file(const char *path, char *const argv[]);

/* memfd 执行；被拦时退化成 tmpdir 下的临时文件，返回即失败 */
int nt_exec_mem(const unsigned char *data, size_t len, const char *tmpdir,
                char *const argv[]);

#endif /* NT_UTIL_H */
