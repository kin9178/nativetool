#ifndef NT_UI_H
#define NT_UI_H

/* 极简终端 UI 辅助：对齐、分隔线、颜色。
 * 中文是双宽字符，用 ui_w() 算显示宽度才能对齐。 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static inline int ui_color(void)
{
    static int on = -1;
    if (on < 0)
        on = isatty(STDOUT_FILENO) && getenv("NO_COLOR") == NULL;
    return on;
}

#define UI_RST  "\033[0m"
#define UI_B    "\033[1m"
#define UI_DIM  "\033[2m"
#define UI_CYA  "\033[36m"
#define UI_GRN  "\033[32m"
#define UI_RED  "\033[31m"

static inline const char *ui_c(const char *code)
{
    return ui_color() ? code : "";
}

/* UTF-8 字符串的显示宽度（CJK 记 2） */
static inline int ui_w(const char *s)
{
    int w = 0;
    const unsigned char *p = (const unsigned char *)s;

    while (*p) {
        unsigned int cp;
        if (*p < 0x80) {
            cp = *p++;
            w += 1;
            continue;
        } else if ((*p & 0xE0) == 0xC0) {
            cp = ((unsigned)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0) {
            cp = ((unsigned)(p[0] & 0x0F) << 12) |
                 ((unsigned)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else {
            cp = ((unsigned)(p[0] & 0x07) << 18) |
                 ((unsigned)(p[1] & 0x3F) << 12) |
                 ((unsigned)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        }

        if ((cp >= 0x1100 && cp <= 0x115F) ||
            (cp >= 0x2E80 && cp <= 0x303E) ||
            (cp >= 0x3041 && cp <= 0x33FF) ||
            (cp >= 0x3400 && cp <= 0x4DBF) ||
            (cp >= 0x4E00 && cp <= 0x9FFF) ||
            (cp >= 0xA000 && cp <= 0xA4CF) ||
            (cp >= 0xAC00 && cp <= 0xD7A3) ||
            (cp >= 0xF900 && cp <= 0xFAFF) ||
            (cp >= 0xFE30 && cp <= 0xFE4F) ||
            (cp >= 0xFF00 && cp <= 0xFF60) ||
            (cp >= 0xFFE0 && cp <= 0xFFE6))
            w += 2;
        else
            w += 1;
    }
    return w;
}

/* 打印 s，再用空格补齐到 width 列 */
static inline void ui_pad(const char *s, int width)
{
    int w = ui_w(s);
    fputs(s, stdout);
    for (int i = w; i < width; i++)
        putchar(' ');
}

/* 分隔线：颜色 + 宽度 */
static inline void ui_rule(int width)
{
    printf("  %s", ui_c(UI_DIM));
    for (int i = 0; i < width; i++)
        fputs("─", stdout);
    printf("%s\n", ui_c(UI_RST));
}

/* 左标签 + 右对齐的值 */
static inline void ui_row(int num, const char *label, int label_w,
                          const char *right)
{
    printf("  %s%d%s  ", ui_c(UI_CYA), num, ui_c(UI_RST));
    ui_pad(label, label_w);
    printf("  %s\n", right);
}

#endif /* NT_UI_H */
