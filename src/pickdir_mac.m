/* pickdir_mac —— macOS 的"选择文件夹"：NSOpenPanel。
 * AppKit 只能在主线程弹窗，所以 pick 线程把活儿投递到主队列、原地等结果
 * （与 Windows 版"阻塞当前线程直到用户选完"的语义一致）。 */
#import <Cocoa/Cocoa.h>
#include "pickdir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile int g_ui_loop = 0;
void ds_ui_loop_set(int on) { g_ui_loop = on ? 1 : 0; }
int ds_ui_loop_on(void) { return g_ui_loop; }

typedef struct {
    volatile int done;      /* 主线程写、pick 线程轮询（volatile + 屏障，见下） */
    int rc;                 /* 1=选中 0=取消 -1=失败 */
    char path[2048];
    char msg[300];
    char start[1200];
} PCtx;

/* 主线程上跑：弹 NSOpenPanel，写结果，最后置 done。 */
@interface SonarPickRunner : NSObject
- (void)go:(NSValue *)v;
@end

@implementation SonarPickRunner
- (void)go:(NSValue *)v
{
    PCtx *c = (PCtx *)[v pointerValue];
    @autoreleasepool {
        NSOpenPanel *p = [NSOpenPanel openPanel];
        p.canChooseFiles = NO;
        p.canChooseDirectories = YES;
        p.allowsMultipleSelection = NO;
        p.canCreateDirectories = YES;
        if (c->start[0] == '/') {
            NSString *sp = [NSString stringWithUTF8String:c->start];
            if (sp) p.directoryURL = [NSURL fileURLWithPath:sp isDirectory:YES];
        }
        if ([p runModal] == NSModalResponseOK && p.URL) {
            const char *fp = p.URL.fileSystemRepresentation;
            if (fp && fp[0]) {
                snprintf(c->path, sizeof c->path, "%s", fp);
                c->rc = 1;
            } else {
                snprintf(c->msg, sizeof c->msg, "拿到的路径不是本机磁盘路径，换一个再试。");
                c->rc = -1;
            }
        } else {
            c->rc = 0;   /* 用户点了取消 */
        }
    }
    __sync_synchronize();   /* 结果先落、屏障、再 done——轮询方看到 done 必见完整结果 */
    c->done = 1;
}
@end

int ds_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz)
{
    if (out_utf8) *out_utf8 = NULL;
    if (msg && msgsz) msg[0] = 0;
    if (!ds_ui_loop_on()) {
        if (msg && msgsz)
            snprintf(msg, msgsz, "应用窗口没开着——文件夹选择框只有在程序自己的窗口里才能弹。可以直接手填路径。");
        return -1;
    }
    PCtx *c = (PCtx *)calloc(1, sizeof(PCtx));
    if (!c) return -1;
    c->rc = -1;
    if (start_utf8) snprintf(c->start, sizeof c->start, "%s", start_utf8);

    SonarPickRunner *runner = [[SonarPickRunner alloc] init];
    [runner performSelectorOnMainThread:@selector(go:)
                             withObject:[NSValue valueWithPointer:c]
                          waitUntilDone:NO];

    /* 轮询等结果（15 分钟封顶；服务端另有 10 分钟看门狗，这里只是二道保险）。
     * 超时不 free(c)：主线程的 runModal 还可能回来写它——ctx 故意泄漏，换零竞态。 */
    for (int i = 0; i < 15 * 60 * 50 && !c->done; i++) usleep(20 * 1000);
    if (!c->done) {
        [runner release];
        if (msg && msgsz) snprintf(msg, msgsz, "选择窗口一直没回应，已放弃等待。");
        return -1;
    }
    int rc = c->rc;
    if (rc == 1 && out_utf8) *out_utf8 = strdup(c->path);
    if (rc == -1 && msg && msgsz) snprintf(msg, msgsz, "%s", c->msg[0] ? c->msg : "没能打开选择窗口。");
    free(c);
    [runner release];
    return rc;
}
