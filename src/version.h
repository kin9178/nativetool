#ifndef NT_VERSION_H
#define NT_VERSION_H

/* 改版本号只需要改这里 */
#define NT_VERSION "3.0.0"

#if defined(__aarch64__)
#define NT_ABI "arm64-v8a"
#elif defined(__arm__)
#define NT_ABI "armeabi-v7a"
#elif defined(__x86_64__)
#define NT_ABI "x86_64"
#elif defined(__i386__)
#define NT_ABI "x86"
#elif defined(__riscv)
#define NT_ABI "riscv64"
#else
#define NT_ABI "unknown"
#endif

#endif /* NT_VERSION_H */
