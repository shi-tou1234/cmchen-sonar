#!/usr/bin/env python3
"""应用窗口探针（验收用）：确认应用模式真的开出了一个"自己的窗口"，而且里面画出了界面。

查四件事：
  ① 进程有没有一个可见的顶层窗口，类名是 SonarApp（不是控制台）；
  ② 窗口标题是不是变成了页面的标题（说明 WebView2 把页面加载了、JS 也跑了）；
  ③ 把窗口画面抓下来数颜色种类（纯白/纯黑说明什么都没画出来）；
  ④ 「黑窗」有没有藏起来（应用模式不该同时杵着一个控制台）。

用法: python tools/app_probe.py <pid> [--close] [--png 输出路径]
输出: 一行 JSON；退出码 0=通过。
"""
import ctypes
import ctypes.wintypes as wt
import json
import sys

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
PAGE_TITLE_KEY = "cmchen Sonar"


class BMIH(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
                ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]


def top_windows(pid):
    out = []
    P = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)

    def cb(h, _l):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value != pid or not user32.IsWindowVisible(h):
            return True
        cls = ctypes.create_unicode_buffer(128)
        user32.GetClassNameW(h, cls, 128)
        n = user32.GetWindowTextLengthW(h)
        t = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(h, t, n + 1)
        r = wt.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        out.append({"hwnd": h, "cls": cls.value, "title": t.value,
                    "rect": [r.left, r.top, r.right, r.bottom]})
        return True

    user32.EnumWindows(P(cb), 0)
    return out


def capture(hwnd, w, h, path=None):
    hdc = user32.GetWindowDC(hwnd)
    mdc = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    gdi32.SelectObject(mdc, bmp)
    user32.PrintWindow(hwnd, mdc, 2)          # PW_RENDERFULLCONTENT：能抓到 WebView2 内容
    bi = BMIH()
    bi.biSize = ctypes.sizeof(BMIH)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mdc, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mdc)
    user32.ReleaseDC(hwnd, hdc)
    if path:
        try:
            from PIL import Image
            Image.frombuffer("RGBA", (w, h), buf, "raw", "BGRA", 0, 1).convert("RGB").save(path)
        except Exception:
            pass
    return buf.raw


def main():
    pid = int(sys.argv[1])
    do_close = "--close" in sys.argv
    png = sys.argv[sys.argv.index("--png") + 1] if "--png" in sys.argv else None
    ws = top_windows(pid)
    app = next((w for w in ws if w["cls"] == "SonarApp"), None)
    console = [w for w in ws if w["cls"] == "ConsoleWindowClass"]
    res = {"windows": ws, "app_window": bool(app), "console_visible": bool(console)}
    if app:
        r = app["rect"]
        w, h = r[2] - r[0], r[3] - r[1]
        px = capture(app["hwnd"], w, h, png)
        colors = len({px[i:i + 4] for i in range(0, len(px), 4)})
        res.update({"title": app["title"], "size": [w, h], "distinct_colors": colors,
                    "title_ok": PAGE_TITLE_KEY in app["title"], "painted": colors > 200})
        if do_close:
            user32.PostMessageW(app["hwnd"], 0x0010, 0, 0)   # WM_CLOSE
    print(json.dumps(res, ensure_ascii=False))
    ok = bool(app) and res.get("title_ok") and res.get("painted") and not console
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
