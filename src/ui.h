/*
 * ui.h —— 终端输出：颜色、宽度、横线、框、节点表、进度条
 *
 * 所有“长什么样”的事都集中在这里，业务代码只管调用。
 */
#ifndef NT_UI_H
#define NT_UI_H

#include <stddef.h>

#define UI_BOLD  "\033[1m"
#define UI_DIM   "\033[2m"
#define UI_CYAN  "\033[36m"
#define UI_GREEN "\033[32m"
#define UI_RED   "\033[31m"
#define UI_RESET "\033[0m"

int ui_tty(void);
const char *ui_c(const char *code);      /* 不是终端就返回空串 */
int ui_width(const char *s);             /* 汉字算 2 列 */
int ui_cols(void);

void ui_rule(int cols);
void ui_banner(const char *version, const char *abi, const char *launcher);
void ui_box(const char *title, const char *text, size_t len);
void ui_ok(const char *msg);
void ui_warn(const char *msg);
void ui_fail(const char *msg);

/* 节点表一行：ms >= 0 正常；kind 1 = 连不上，2 = TLS 握手失败 */
void ui_node_line(int idx, const char *name, int ms, int kind, int err,
                  int is_best, int is_cur);

/* 单行进度条：begin 后由 tick 不断刷新，end 擦掉整行 */
void ui_progress_enable(int on);
void ui_progress_begin(size_t total);
void ui_progress_tick(size_t n);
void ui_progress_end(void);

#endif /* NT_UI_H */
