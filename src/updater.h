#ifndef NT_UPDATER_H
#define NT_UPDATER_H

/* 处理 "update" 子命令：检查 / 下载 / 校验 / 原子替换自身 */
int cmd_update(int argc, char **argv);

/* 交互式切换更新源（直连 / 镜像），写入 nativetool.conf */
int cmd_source(void);

/* 让报错信息带上程序名 */
void updater_set_prog(const char *name);

#endif /* NT_UPDATER_H */
