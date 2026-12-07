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

# 公共加固/减面（三平台同口径，GCC/clang 都认）：不写 .comment 标识、去掉用不着的
# 异常展开表、函数/数据分段配合链接期 gc-sections 减体积。2026-10-05 审查修订：
# 原先只写在 Windows 分支，POSIX 构建在裸奔——提到公共段。
HARDEN := -fno-ident -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections

ifdef OS
# ---------------- Windows（MinGW-w64） ----------------
CC      = gcc
WINDRES ?= windres
OBJCOPY ?= objcopy
PY      ?= python
EXE     := build/cmchen-sonar.exe
# 与旧 forge.bat 逐字一致：MinGW printf 宏、Win10 API 门槛、PE 加固三件套
# （-flto 见下面公共段落的说明）
CPPFLAGS += -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
CFLAGS   += -std=c99 -O2 -Wall -Wextra -flto
LDFLAGS  := -mwindows -static -s -flto -Wl,--gc-sections -Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va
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
# （-flto 见下面公共段落的说明）
CFLAGS  += -std=gnu99 -O2 -Wall -Wextra -flto
RES     :=
ifeq ($(UNAME_S),Darwin)
LDFLAGS := -Wl,-dead_strip -flto
LDLIBS  := -framework Cocoa -framework WebKit
PLATFORM_SRC := src/xplat_posix.c src/trash_posix.c src/pickdir_mac.m src/appwin_mac.m
else
WEBKIT_PKG := $(shell pkg-config --exists webkit2gtk-4.1 && echo webkit2gtk-4.1 || echo webkit2gtk-4.0)
CFLAGS  += $(shell pkg-config --cflags gtk+-3.0 $(WEBKIT_PKG))
LDFLAGS := -Wl,--gc-sections -flto
LDLIBS  := $(shell pkg-config --libs gtk+-3.0 $(WEBKIT_PKG))
PLATFORM_SRC := src/xplat_posix.c src/trash_posix.c src/pickdir_gtk.c src/appwin_gtk.c
endif
endif

# 消毒器构建（SAN=1）：ASan + UBSan，抓内存错误与未定义行为——
# CI 的 Linux san 任务用（`make SAN=1`）；本地普通构建不带（发布口径 -O2）。
# 注意：MinGW 的 ASan 支持不完整，SAN=1 只面向 POSIX。
ifdef SAN
CFLAGS  += -fsanitize=address,undefined -fno-omit-frame-pointer -g
LDFLAGS += -fsanitize=address,undefined
endif

# 警告即错误（WERROR=1）：CI 门禁用（Windows 主矩阵 + Linux san 任务带，
# mac 暂不带——本地没有 clang 环境可先验证，避免把 CI 打红）。
ifdef WERROR
CFLAGS += -Werror
endif

# 平台无关的公共源（纯逻辑 + 平台层公共件）
CORE_SRC := src/fsutil.c src/crypto_portable.c src/cli_wargs.c src/plan.c src/scan.c \
            src/topk.c src/treemap.c src/dedup.c src/xxh_impl.c src/rules.c \
            src/purge.c src/webcrypt.c src/strmask.c
SERVER_SRC := src/webserver.c src/webassets.c src/dsight.c
SRCS := $(CORE_SRC) $(PLATFORM_SRC) $(SERVER_SRC)

.PHONY: all cli assets test clean
all: cli

# 资源生成不能只写成 cli 的并列前置：`make -j` 会让编译器在 tools/embed_assets.py
# 正重写 src/webassets.c 的时候去读它（首次构建还会跟 mkdir 抢跑）。下面把 assets
# 挂成所有对象的顺序前置，先后由依赖图决定；cli 上仍留一份，保证只改 web/ 也会重跑。
cli: assets $(EXE)

# 内嵌资源每次构建前重生成（gzip mtime=0 + 文件名派生种子，字节级可复现）
assets: | build
	$(PY) tools/embed_assets.py

# build/ 目录本身也是一个目标：缺了就建，存在就什么都不做（不参与"是否过期"判断）
build:
	$(PY) -c "import os; os.makedirs('build', exist_ok=True)"

# LTO（-flto）说明：跨模块内联对这种小函数密集的代码是零风险免费收益（编译/链接两头都要带）；
# 刻意不加 -march=native——产物要分发给别人的，按本机指令集编译会在别人的机器上非法指令。
# 增量编译：每源文件一个 .o（-MMD 依赖文件让头文件改动也正确触发重编），改一个文件只重编
# 那一个——全量重编 1.7 万行的时代改一行 webserver.c 也要整编一遍。基名各不相同
#（xplat_win/xplat_posix、appwin/appwin_gtk/appwin_mac…），同一目录下平铺不会撞名。
#
# 对象放 build/obj-<配置>/：SAN/WERROR 是编译期开关，切换后旧对象必须作废——
# 同一个目录里混着 ASan 对象与非 ASan 对象，-flto 下往往到链接期才炸，报错还指不到
# 配置切换这件事上。配置进目录名，换开关就是换一组干净对象；exe 路径不变。
BUILDCFG := $(if $(SAN),san,plain)$(if $(WERROR),-werror,)
OBJDIR   := build/obj-$(BUILDCFG)
OBJS := $(addprefix $(OBJDIR)/,$(notdir $(SRCS)))
OBJS := $(OBJS:.c=.o)
OBJS := $(OBJS:.m=.o)

$(OBJDIR):
	$(PY) -c "import os; os.makedirs('$(OBJDIR)', exist_ok=True)"

# 每个对象都等资源生成：webassets.c 是生成物，绝不能在它写到一半时开始编译。
$(OBJS): | assets

# -isystem third_party：第三方头按系统头待遇——它们自身的告警（WebView2.h 的
# extern 初始化警告等）不该拦下自家的 -Werror 门禁。
$(OBJDIR)/%.o: src/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(HARDEN) -isystem third_party -MMD -MP -c $< -o $@

$(OBJDIR)/%.o: src/%.m | $(OBJDIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(HARDEN) -isystem third_party -MMD -MP -c $< -o $@

$(EXE): $(OBJS) $(RES)
	$(CC) $(OBJS) $(RES) $(LDFLAGS) -o $@ $(LDLIBS)
ifdef OS
	$(OBJCOPY) --remove-section=.comment --remove-section=.note.gnu.gold-version $(EXE) || echo harden skipped
endif

-include $(OBJS:.o=.d)

# Windows 的图标+版本资源（$(EXE) 把它当前置依赖，链接前自动先编它）
ifdef OS
build/resources.o: assets/resources.rc assets/app.ico
	$(PY) -c "import os; os.makedirs('build', exist_ok=True)"
	$(WINDRES) --codepage=65001 assets/resources.rc -O coff -o $@
endif

test: all
	bash tools/run_tests.sh

clean:
	$(PY) -c "import glob, os, shutil; [os.remove(f) for f in glob.glob('build/*') if os.path.isfile(f)]; [shutil.rmtree(d, ignore_errors=True) for d in glob.glob('build/obj-*')]"
