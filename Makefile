# cmchen Sonar —— macOS / Linux 构建（Windows 用 forge.bat）。
#
# 为什么有这个文件：v2.0.0 起工程分成了「平台无关的核心」+「平台层」两层，
#   src/plat_*.c / trash_*.c / pickdir_*.c / appwin_*.c  里带 _win / _posix 后缀的按平台编一份；
#   其余源文件一个 Win32 头都不许 include（tools/run_tests.sh 里有断言盯着这条）。
# 于是同一个功能内核在三个平台上编的是同一份代码，只是底层系统调用不同。
#
# 用法：
#   make            # 产出 build/cmchen-sonar
#   make check      # 跑 POSIX 侧验收（需要 python3）
#   make clean
CC      ?= cc
CFLAGS  ?= -std=gnu99 -O2 -Wall -Wextra
# 大文件定位（fseeko/ftello）在 32 位系统上要靠它才拿到 64 位 off_t
CFLAGS  += -D_FILE_OFFSET_BITS=64
# 与 forge.bat 的 STRICT 对齐：把"隐式声明 / 指针从 int 截断"这类警告升成错误。
# 为什么值得这么严：v2.0.0 第一次提交就是栽在这上面——本地 MinGW 只警告、照常编过，
# 云端 GCC 与 POSIX 编译器直接报错，症状却是"构建全绿之后所有测试一起失败"。
# 这类问题在编得过的那台机器上永远看不见，所以宁可在编译期就炸。
CFLAGS  += -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
           -Werror=int-conversion -Werror=implicit-int
LDLIBS  += -lpthread -lm

BUILD := build
BIN   := $(BUILD)/cmchen-sonar

# 平台无关的核心：三平台编同一份
PORTABLE := \
	src/pathutil.c src/crypto.c src/cli_wargs.c src/plan.c src/scan.c \
	src/topk.c src/treemap.c src/dedup.c src/xxh_impl.c src/rules.c \
	src/trash.c src/purge.c src/snap.c src/webcrypt.c src/webserver.c \
	src/webassets.c src/dsight.c
# POSIX 侧的平台实现（Windows 侧对应的是 plat_win.c / trash_win.c / pickdir_win.c / appwin_win.c）
PLATFORM := src/plat_posix.c src/trash_posix.c src/pickdir_posix.c src/appwin_posix.c

SRC := $(PORTABLE) $(PLATFORM)
OBJ := $(SRC:src/%.c=$(BUILD)/%.o)

.PHONY: all check clean

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(OBJ) -o $@ $(LDLIBS)
	@echo "BUILD_OK $@"

$(BUILD)/%.o: src/%.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Ithird_party -c $< -o $@

# POSIX 侧验收：与 Windows 的 tools/run_tests.sh 覆盖同一批性质
# （fixture 扫描口径 / 去重 / 三盏灯 / 快照 / 内嵌资源往返 / 回收站语义 / 删除红线）。
check: $(BIN)
	bash tools/run_tests_posix.sh

clean:
	rm -rf $(BUILD)
