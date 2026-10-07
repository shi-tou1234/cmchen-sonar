#!/usr/bin/env python3
"""gen_strblob.py — 敏感字符串掩码的生成器（唯一事实源）。

为什么：第三方逆向报告证实，规则表的"模式"与反调试工具黑名单此前以明文躺在 exe 里，
`strings` 一跑就全拿到。本脚本把这些字符串按 splitmix64 流异或打掩码后写入
`src/strblob.h`；运行时由 `src/strmask.c` 解回（规则表首次匹配前预解码进静态表、黑名单在 -DDS_ANTIDEBUG=1 构建里启动时解一次）。
**这是抬逆向成本，不是"防住"**——静态分析高手照样能从解码函数反推（与课程设计报告第八章一致）。

用法：
    python tools/gen_strblob.py           # 写出 src/strblob.h
    python tools/gen_strblob.py --check   # 只校验现有文件与本脚本一致（验收对账用）

改了下面 MASTER 里的字符串之后必须重跑本脚本，否则 `--check` 会让验收变红
（run_tests.sh 的 strblob_sync 断言盯着）。
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "src" / "strblob.h"

MASK_SEED = 0x5A17C0DE7  # 与 src/strmask.c 里的种子一致

# ---- 唯一事实源：规则模式（key 用于 RULE_PAT(key)）与工具黑名单 ----
RULE_PATTERNS = {
    "temp": "temp",
    "npm_cache": "npm-cache",
    "npm_cacache": "npm/_cacache",
    "pip_cache": "pip/cache",
    "pip_cache_dash": "pip-cache",
    "pip_cache_win": "pip\\cache",
    "dot_cache": ".cache/",
    "var_cache": "var/cache/",
    "nuget_packages": "nuget/packages/",
    "chrome_cache": "chrome/user data/*/cache",
    "chrome_code_cache": "chrome/user data/*/code cache",
    "chrome_gpucache": "chrome/user data/*/gpucache",
    "ff_cache2": "mozilla/firefox/profiles/*/cache2",
    "node_modules": "node_modules",
    "downloads": "downloads",
    "documents": "documents",
    "pictures": "pictures",
    "appdata_huge": "appdata_huge",
    "program_files": "program files",
    "programdata": "programdata",
    "etc_dir": "etc/",
    "ssh_dir": ".ssh/",
}

RE_TOOLS = [
    "x64dbg", "x32dbg", "windbg", "ollydbg",
    "ida64", "idaq64", "idaw64", "idapro",
    "ghidra", "cheatengine", "scylla", "megadumper", "extreme dumper",
    "binary ninja", "radare2", "x96dbg",
]


def sm64(z: int) -> int:
    M = (1 << 64) - 1
    z = (z + 0x9E3779B97F4A7C15) & M
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M
    return z ^ (z >> 31)


def mask_bytes(b: bytes) -> bytes:
    out = bytearray()
    ctr = MASK_SEED
    for x in b:
        out.append(x ^ (sm64(ctr) & 0xFF))
        ctr = (ctr + 1) & ((1 << 64) - 1)
    return bytes(out)


def arr(name: str, data: bytes) -> str:
    body = ",".join("0x%02x" % x for x in data)
    return f"static const unsigned char {name}[] = {{ {body} }};\n"


def generate() -> str:
    L = []
    L.append("/* 自动生成（tools/gen_strblob.py）——请勿手改；改字符串请改生成器并重跑。 */\n")
    L.append("#ifndef STRBLOB_H\n#define STRBLOB_H\n\n")
    L.append("/* 规则模式（掩码字节；长度=sizeof-0，解码后不以 NUL 结尾，由 ds_unmask 补） */\n")
    for key, s in RULE_PATTERNS.items():
        L.append(arr("sb_pat_" + key.replace("-", "_"), mask_bytes(s.encode("utf-8"))))
    L.append("\n#define RULE_PAT(key) sb_pat_##key, (unsigned short)sizeof(sb_pat_##key)\n")
    L.append("\n/* 调试器/逆向工具进程名黑名单（掩码字节） */\n")
    for i, s in enumerate(RE_TOOLS):
        L.append(arr("sb_tool_%d" % i, mask_bytes(s.encode("utf-8"))))
    L.append("\n#define SB_TOOL_COUNT %d\n" % len(RE_TOOLS))
    L.append("static const unsigned char *const sb_tools[] = {\n")
    for i in range(len(RE_TOOLS)):
        L.append("    sb_tool_%d,\n" % i)
    L.append("};\n")
    L.append("static const unsigned short sb_tool_len[] = {\n")
    for i, s in enumerate(RE_TOOLS):
        L.append("    (unsigned short)%d,\n" % len(s.encode("utf-8")))
    L.append("};\n")
    L.append("\n#endif\n")
    return "".join(L)


def main() -> int:
    content = generate()
    if "--check" in sys.argv:
        cur = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        if cur == content:
            print("STRBLOB_OK (in sync)")
            return 0
        print("STRBLOB_STALE: src/strblob.h 与工具生成器不一致——请跑 python tools/gen_strblob.py")
        return 1
    OUT.write_text(content, encoding="utf-8", newline="\n")
    print("wrote", OUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
