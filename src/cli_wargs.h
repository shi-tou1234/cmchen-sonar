/* 命令行参数 → UTF-8 argv。
 * Windows: 走 CommandLineToArgvW 再转 UTF-8——绕开 mingw 的 ACP argv 在中文 cwd/参数下的乱码。
 * POSIX:   main 的 argv 本来就是 UTF-8 字节串，原样拷一份即可（保持"调用方拿到的都是 UTF-8"）。 */
#ifndef CLI_WARGS_H
#define CLI_WARGS_H

typedef struct { int argc; char **argv; } Args;

/* argc/argv 来自 main。Windows 侧会忽略它们（改用 GetCommandLineW），
 * POSIX 侧直接用它们——因为 Windows 上 argv 可能已经被 ACP 转换坏掉了。 */
int args_parse(Args *a, int argc, char **argv);
void args_free(Args *a);

#endif
