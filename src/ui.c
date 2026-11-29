/*
 * ui.c —— 终端输出实现
 */
#define _GNU_SOURCE

#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/ioctl.h>

static int g_color = -1;

int ui_tty(void)
{
    return isatty(STDOUT_FILENO);
}

const char *ui_c(const char *code)
{
    if (g_color < 0) {
        const char *nc = getenv("NO_COLOR");
        g_color = ui_tty() && !(nc && *nc);
    }
    return g_color ? code : "";
}

int ui_width(const char *s)
{
    int w = 0;
    const unsigned char *p = (const unsigned char *)s;

    while (*p) {
        unsigned cp = 0;
        int n = 1;

        if (*p < 0x80) {
            cp = *p;
        } else if ((*p & 0xE0) == 0xC0) {
            cp = *p & 0x1F;
            n = 2;
        } else if ((*p & 0xF0) == 0xE0) {
            cp = *p & 0x0F;
            n = 3;
        } else if ((*p & 0xF8) == 0xF0) {
            cp = *p & 0x07;
            n = 4;
        } else {
            p++;
            w++;
            continue;
        }
        for (int i = 1; i < n && p[i]; i++)
            cp = (cp << 6) | (p[i] & 0x3F);

        int wide = (cp >= 0x1100 && cp <= 0x115F) ||
                   (cp >= 0x2E80 && cp <= 0xA4CF) ||
                   (cp >= 0xAC00 && cp <= 0xD7A3) ||
                   (cp >= 0xF900 && cp <= 0xFAFF) ||
                   (cp >= 0xFE30 && cp <= 0xFE4F) ||
                   (cp >= 0xFF00 && cp <= 0xFF60) ||
                   (cp >= 0xFFE0 && cp <= 0xFFE6) ||
                   (cp >= 0x20000);
        w += wide ? 2 : 1;
        p += n;
    }
    return w;
}

int ui_cols(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40)
        return (int)ws.ws_col;
    return 80;
}

void ui_rule(int cols)
{
    if (cols <= 0)
        cols = 44;
    printf("  ");
    for (int i = 0; i < cols; i++)
        fputs("─", stdout);
    printf("\n");
}

void ui_banner(const char *version, const char *abi, const char *launcher)
{
    printf("\n  %snativetool%s %s%s%s · %s%s%s\n", ui_c(UI_BOLD), ui_c(UI_RESET),
           ui_c(UI_GREEN), version, ui_c(UI_RESET),
           ui_c(UI_DIM), abi, ui_c(UI_RESET));
    if (launcher && *launcher)
        printf("  %s启动器 %s%s\n", ui_c(UI_DIM), launcher, ui_c(UI_RESET));
    ui_rule(44);
}

void ui_box(const char *title, const char *text, size_t len)
{
    if (!text || len == 0)
        return;

    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r'))
        len--;
    if (len == 0)
        return;

    printf("\n  %s┌─ %s%s\n", ui_c(UI_CYAN), title, ui_c(UI_RESET));

    size_t start = 0;
    while (start < len) {
        size_t end = start;
        while (end < len && text[end] != '\n')
            end++;
        printf("  %s│%s ", ui_c(UI_CYAN), ui_c(UI_RESET));
        fwrite(text + start, 1, end - start, stdout);
        printf("\n");
        if (end < len)
            end++;
        start = end;
    }
    printf("  %s└%s\n\n", ui_c(UI_CYAN), ui_c(UI_RESET));
}

void ui_ok(const char *msg)
{
    printf("  %s✓%s %s\n", ui_c(UI_GREEN), ui_c(UI_RESET), msg);
}

void ui_warn(const char *msg)
{
    printf("  %s!%s %s\n", ui_c(UI_CYAN), ui_c(UI_RESET), msg);
}

void ui_fail(const char *msg)
{
    printf("  %s✗%s %s\n", ui_c(UI_RED), ui_c(UI_RESET), msg);
}

void ui_node_line(int idx, const char *name, int ms, int kind, int err,
                  int is_best, int is_cur)
{
    int pad = 18 - ui_width(name);
    if (pad < 0)
        pad = 0;

    printf("   %s%d%s  %s", ui_c(UI_DIM), idx, ui_c(UI_RESET), name);
    for (int i = 0; i < pad; i++)
        putchar(' ');

    if (ms >= 0)
        printf("%s%5d ms%s", ui_c(UI_GREEN), ms, ui_c(UI_RESET));
    else if (kind == 2)
        printf("%s不通  TLS -0x%04x%s", ui_c(UI_RED), (unsigned)-err, ui_c(UI_RESET));
    else
        printf("%s不通  连不上%s", ui_c(UI_RED), ui_c(UI_RESET));

    if (is_best)
        printf("   %s← 最快%s", ui_c(UI_GREEN), ui_c(UI_RESET));
    else if (is_cur)
        printf("   %s← 当前%s", ui_c(UI_DIM), ui_c(UI_RESET));

    printf("\n");
}

/* ------------------------------------------------------------------ */
/* 进度条：固定一行，原地刷新                                            */
/* ------------------------------------------------------------------ */

static int g_p_on = 1;
static int g_p_draw;
static size_t g_p_total, g_p_got;
static double g_p_t0, g_p_last;

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void ui_progress_enable(int on)
{
    g_p_on = on;
}

void ui_progress_begin(size_t total)
{
    g_p_total = total;
    g_p_got = 0;
    g_p_t0 = g_p_last = now_sec();
    g_p_draw = g_p_on && ui_tty();
}

static void progress_paint(void)
{
    char line[512];
    int cells = ui_cols() - 52;
    if (cells < 10)
        cells = 10;
    if (cells > 28)
        cells = 28;

    double el = now_sec() - g_p_t0;
    double mb = (double)g_p_got / 1048576.0;
    double speed = el > 0.05 ? mb / el : 0.0;

    int pct = 0;
    if (g_p_total > 0) {
        pct = (int)(g_p_got * 100 / g_p_total);
        if (pct > 100)
            pct = 100;
    }

    char bar[64];
    int fill = g_p_total > 0 ? pct * cells / 100 : 0;
    for (int i = 0; i < cells; i++)
        bar[i] = i < fill ? '#' : '-';
    bar[cells] = '\0';

    if (g_p_total > 0) {
        double left = (double)(g_p_total - g_p_got) / 1048576.0;
        int eta = speed > 0.005 ? (int)(left / speed + 0.5) : -1;
        snprintf(line, sizeof line,
                 "  [%s] %3d%%  %6.1f/%6.1f MB  %5.2f MB/s  剩 %2ds",
                 bar, pct, mb, (double)g_p_total / 1048576.0, speed, eta < 0 ? 0 : eta);
    } else {
        snprintf(line, sizeof line, "  [%s] %7.1f MB  %5.2f MB/s", bar, mb, speed);
    }

    printf("\r%s\033[K", line);
    fflush(stdout);
}

void ui_progress_tick(size_t n)
{
    if (!g_p_draw)
        return;
    g_p_got += n;

    double t = now_sec();
    if (g_p_total > 0 && g_p_got >= g_p_total) {
        progress_paint();
        return;
    }
    if (t - g_p_last < 0.15)
        return;
    g_p_last = t;
    progress_paint();
}

void ui_progress_end(void)
{
    if (!g_p_draw)
        return;
    g_p_draw = 0;
    printf("\r\033[K");
    fflush(stdout);
}
