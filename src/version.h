/*
 * version.h —— 版本与 ABI，构建脚本会覆盖 NT_VERSION
 */
#ifndef NT_VERSION_H
#define NT_VERSION_H

/* 本体版本：跟随发布，写进清单的 version= */
#define NT_VERSION "7.0.0"

/* 这个 ELF 自己的版本，用来判断要不要自更新 */
#define NT_LAUNCHER_VERSION "4.0.0"

/* 更新源：构建时可由 MANIFEST_URL=... 覆盖 */
#ifndef NT_MANIFEST_URL
#define NT_MANIFEST_URL "https://github.com/kin9178/nativetool/releases/latest/download/latest.txt"
#endif

#if defined(__aarch64__)
#  define NT_ABI "arm64-v8a"
#elif defined(__armv7__) || defined(__arm__)
#  define NT_ABI "armeabi-v7a"
#elif defined(__x86_64__)
#  define NT_ABI "x86_64"
#elif defined(__i386__)
#  define NT_ABI "x86"
#elif defined(__riscv)
#  define NT_ABI "riscv64"
#else
#  define NT_ABI "unknown"
#endif

#endif /* NT_VERSION_H */
