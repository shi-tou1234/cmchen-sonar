/* 宽字符命令行参数 → UTF-8 argv：绕开 mingw ACP argv 在中文 cwd/参数下的乱码。 */
#ifndef CLI_WARGS_H
#define CLI_WARGS_H

typedef struct { int argc; char **argv; } Args;

int args_parse(Args *a);      /* 成功 1；失败 0 */
void args_free(Args *a);

#endif
