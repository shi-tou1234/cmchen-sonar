/* 命令行参数 → UTF-8 argv：Windows 绕开 mingw ACP argv 乱码；POSIX 直接用系统 argv。 */
#ifndef CLI_WARGS_H
#define CLI_WARGS_H

typedef struct { int argc; char **argv; } Args;

int args_parse(Args *a);      /* 成功 1；失败 0（Windows 路径） */
/* POSIX：main(argc, argv) 拿到的本就是 UTF-8，用它装填（仅非 _WIN32 编译） */
int args_set_from_argv(Args *a, int argc, char **argv);
void args_free(Args *a);

#endif
