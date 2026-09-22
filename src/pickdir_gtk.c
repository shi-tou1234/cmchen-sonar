/* pickdir_gtk —— Linux 的"选择文件夹"：GTK3 文件夹选择框。
 * GTK 只能在主线程跑，所以 pick 线程把活儿投递到主循环（g_idle_add）、原地等结果
 * （与 Windows 版"阻塞当前线程直到用户选完"的语义一致）。 */
#include "pickdir.h"
#include "appwin.h"
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile int g_ui_loop = 0;
void ds_ui_loop_set(int on) { g_ui_loop = on ? 1 : 0; }
int ds_ui_loop_on(void) { return g_ui_loop; }

typedef struct {
    volatile int done;
    int rc;
    char path[2048];
    char msg[300];
    char start[1200];
} PCtx;

/* 主循环上跑：弹 GTK 文件夹选择框，写结果，最后置 done。 */
static gboolean pick_idle(gpointer data)
{
    PCtx *c = (PCtx *)data;
    GtkWidget *dlg = gtk_file_chooser_dialog_new(
        "选择文件夹", (GtkWindow *)app_main_hwnd(),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_取消", GTK_RESPONSE_CANCEL,
        "_选择这个文件夹", GTK_RESPONSE_ACCEPT,
        NULL);
    if (c->start[0] == '/')
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dlg), c->start);
    gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    if (resp == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (fn && fn[0]) {
            snprintf(c->path, sizeof c->path, "%s", fn);
            c->rc = 1;
        } else {
            snprintf(c->msg, sizeof c->msg, "拿到的路径不是本机磁盘路径，换一个再试。");
            c->rc = -1;
        }
        g_free(fn);
    } else {
        c->rc = 0;   /* 用户点了取消 */
    }
    gtk_widget_destroy(dlg);
    __sync_synchronize();
    c->done = 1;
    return G_SOURCE_REMOVE;
}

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

    g_idle_add(pick_idle, c);

    /* 轮询等结果（15 分钟封顶；服务端另有 10 分钟看门狗，这里只是二道保险）。
     * 超时不 free(c)：主循环还可能回来写它——ctx 故意泄漏，换零竞态。 */
    for (int i = 0; i < 15 * 60 * 50 && !c->done; i++) usleep(20 * 1000);
    if (!c->done) {
        if (msg && msgsz) snprintf(msg, msgsz, "选择窗口一直没回应，已放弃等待。");
        return -1;
    }
    int rc = c->rc;
    if (rc == 1 && out_utf8) *out_utf8 = strdup(c->path);
    if (rc == -1 && msg && msgsz) snprintf(msg, msgsz, "%s", c->msg[0] ? c->msg : "没能打开选择窗口。");
    free(c);
    return rc;
}
