/* 扫描计划：三模式（拍板 3）生成"扫哪里、跳哪里"。
 *   full   = GetLogicalDrives 枚举全部固定硬盘（DRIVE_FIXED，跳光驱/网络盘/U盘）
 *   quick  = C:\ 整盘但整棵跳过 C:\Windows\
 *   custom = 用户指定的 1 个目录（原样回显，不归一化）
 * 计划 JSON（--plan 验收格式 v1，路径用 Windows 反斜杠风格）：
 *   {"roots":["C:\\"],"excluded":["C:\\Windows\\"]}
 */
#ifndef PLAN_H
#define PLAN_H

#include <stdio.h>

typedef struct {
    char **roots;     /* 每个形如 "C:\" 或用户传入原样；malloc 数组 */
    int nroots;
    char **excluded;  /* 排除前缀（"C:\Windows\" 风格）；扫描层做大小写不敏感前缀匹配 */
    int nexcluded;
} ScanPlan;

/* mode = "full"|"quick"|"custom"；custom 必须给非空 custom_root。失败返回 NULL。 */
ScanPlan *plan_build(const char *mode, const char *custom_root);
int plan_print_json(const ScanPlan *p, FILE *f);
/* 写入缓冲区（NUL 结尾）；buf=NULL 时返回所需字节数（不含 NUL）；空间不足返回 -1 */
int plan_json_buf(const ScanPlan *p, char *buf, size_t bufsz);
void plan_free(ScanPlan *p);

#endif
