# cmchen Sonar —— 三平台统一构建（Windows / macOS / Linux）。
# 唯一事实源：源文件清单与编译参数只在这一份里写；forge.bat 是 Windows 兼容壳
# （多做两件事：exe 正在运行时拒绝构建、提示说得清楚；转发 mingw32-make）。
# CI 三平台也都走这里，构建逻辑不再散落在 yml/bat 两处各抄一遍。
#
# 用法：
#   Windows : forge.bat [cli|clean]   （或直接 mingw32-make [cli|clean]）
#   macOS   : make [all|test|clean]   （需要 Xcode 命令行工具）
#   Linux   : make [all|test|clean]   （需要 libgtk-3-dev + libwebkit2gtk-4.1-dev
#                                      或 4.0 + pkg-config；跑 make test 还要 bash）
#
# 注意：Windows 的最小 make 是 MinGW-w64 自带的 mingw32-make（本机 D:\mingw64\bin）。

ifdef OS
# ---------------- Windows（MinGW-w64） ----------------
CC      = gcc
WINDRES ?= windres
OBJCOPY ?= objcopy
PY      ?= python
EXE     := build/cmchen-sonar.exe
# 与旧 forge.bat 逐字一致：MinGW printf 宏、Win10 API 门槛、PE 加固三件套
CPPFLAGS += -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
CFLAGS   += -std=c99 -O2 -Wall -Wextra
HARDEN   := -fno-ident -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections
LDFLAGS  := -mwindows -static -s -Wl,--gc-sections -Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va
LDLIBS   := -lbcrypt -lshell32 -lole32 -luuid -lws2_32 -ladvapi32
PLATFORM_SRC := src/xplat_win.c src/trash.c src/pickdir.c src/appwin.c
RES      := build/resources.o
else
# ---------------- macOS / Linux ----------------
UNAME_S := $(shell uname -s)
PY      ?= python3
EXE     := build/cmchen-sonar
# gnu99：POSIX 函数（strdup/strcasecmp/localtime_r…）默认可见，不加特性宏
# （macOS 上加 _POSIX_C_SOURCE 会把 arc4random 这类 Darwin 扩展藏起来）
CFLAGS  += -std=gnu99 -O2 -Wall -Wextra
RES     :=
ifeq ($(UNAME_S),Darwin)
LDFLAGS := -Wl,-dead_strip
LDLIBS  := -framework Cocoa -framework WebKit
PLATFORM_SRC := src/xplat_posix.c src/trash_posix.c src/pickdir_mac.m src/appwin_mac.m
else
WEBKIT_PKG := $(shell pkg-config --exists webkit2gtk-4.1 && echo webkit2gtk-4.1 || echo webkit2gtk-4.0)
CFLAGS  += $(shell pkg-config --cflags gtk+-3.0 $(WEBKIT_PKG))
LDFLAGS := -Wl,--gc-sections
LDLIBS  := $(shell pkg-config --libs gtk+-3.0 $(WEBKIT_PKG))
PLATFORM_SRC := src/xplat_posix.c src/trash_posix.c src/pickdir_gtk.c src/appwin_gtk.c
endif
endif

# 平台无关的公共源（纯逻辑 + 平台层公共件）
CORE_SRC := src/fsutil.c src/crypto_portable.c src/cli_wargs.c src/plan.c src/scan.c \
            src/topk.c src/treemap.c src/dedup.c src/xxh_impl.c src/rules.c \
            src/purge.c src/webcrypt.c src/strmask.c
SERVER_SRC := src/webserver.c src/webassets.c src/dsight.c
SRCS := $(CORE_SRC) $(PLATFORM_SRC) $(SERVER_SRC)

.PHONY: all cli assets test clean
all: cli

cli: assets $(EXE)

# 内嵌资源每次构建前重生成（gzip mtime=0 + 文件名派生种子，字节级可复现）
assets:
	$(PY) -c "import os; os.makedirs('build', exist_ok=True)"
	$(PY) tools/embed_assets.py

$(EXE): $(SRCS) $(RES)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(HARDEN) -Ithird_party $(SRCS) $(RES) $(LDFLAGS) -o $@ $(LDLIBS)
ifdef OS
	$(OBJCOPY) --remove-section=.comment --remove-section=.note.gnu.gold-version $(EXE) || echo harden skipped
endif

# Windows 的图标+版本资源（$(EXE) 把它当前置依赖，链接前自动先编它）
ifdef OS
build/resources.o: assets/resources.rc assets/app.ico
	$(PY) -c "import os; os.makedirs('build', exist_ok=True)"
	$(WINDRES) --codepage=65001 assets/resources.rc -O coff -o $@
endif

test: all
	bash tools/run_tests.sh

clean:
	$(PY) -c "import glob, os; [os.remove(f) for f in glob.glob('build/*') if os.path.isfile(f)]"
