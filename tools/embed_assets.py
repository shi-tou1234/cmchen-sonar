#!/usr/bin/env python3
"""把 web/ 内嵌清单（FILES，现 13 项）生成为 src/webassets.c：gzip → 逐字节掩码（按资源名派生密钥流）→ AES-256-CBC → C 字节数组。

为什么是两层：gzip 有固定魔数，一眼能认出来；AES 密文里连"这是一段界面代码"都看不出来。
再叠一层按资源名派生的掩码流，是为了让"侥幸挖到 AES 密钥"也不够——还得知道每个资源各自的
掩码种子才还原得出。密钥本身也拆成 4 段分开存放、中间塞干扰字节。

用法: python tools/embed_assets.py
（forge.bat / CI 自动重生成；产物 src/webassets.c 随 git 提交，作为没有 Python 时的兜底）
"""
import hashlib, json, pathlib, gzip

ROOT = pathlib.Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
OUT = ROOT / "src" / "webassets.c"
MANIFEST = ROOT / "tools" / "asset_manifest.json"
FILES = [("index.html", "ds_web_index"), ("style.css", "ds_web_style"),
         ("pure.js", "ds_web_pure"),
         ("app.js", "ds_web_app"), ("ui.js", "ds_web_ui"),
         ("scan.js", "ds_web_scan"), ("panels.js", "ds_web_panels"),
         ("panel_tm.js", "ds_web_panel_tm"),
         ("algo_demo.js", "ds_web_algo_demo"),
         ("algo_scenes.js", "ds_web_algo_scenes"),
         ("actions.js", "ds_web_actions"),
         ("favicon.png", "ds_web_favicon"), ("brand.png", "ds_web_brand")]

# ---------- 密钥：编译期派生，运行时在 C 侧还原 ----------
PASSPHRASE = b"cmchen-sonar/web/assets/v1"
KEY = hashlib.sha256(PASSPHRASE).digest()          # 32 字节 = AES-256
M64 = (1 << 64) - 1


def sm64(x: int) -> int:
    """splitmix64 —— Python / C 两侧逐字节一致"""
    x = (x + 0x9E3779B97F4A7C15) & M64
    x = ((x ^ (x >> 30)) * 0xBF58476D1CE4E5B9) & M64
    x = ((x ^ (x >> 27)) * 0x94D049BB133111EB) & M64
    return (x ^ (x >> 31)) & M64


def fnv1a32(data: bytes) -> int:
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def mask_stream(data: bytes, seed: int) -> bytes:
    """第二层：按 (资源名种子 + 位置) 派生掩码流逐字节异或"""
    return bytes(b ^ (sm64(seed + i) & 0xFF) for i, b in enumerate(data))


# ---------- 纯 Python AES-256（只做加密；CI 上零依赖） ----------
SBOX = [
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
]
RCON = [0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36,0x6c,0xd8,0xab,0x4d]


def _xt(a: int) -> int:
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else (a << 1) & 0xFF


def _expand_key(key: bytes):
    w = [list(key[i * 4:i * 4 + 4]) for i in range(8)]
    for i in range(8, 60):
        t = list(w[i - 1])
        if i % 8 == 0:
            t = t[1:] + t[:1]
            t = [SBOX[b] for b in t]
            t[0] ^= RCON[i // 8 - 1]
        elif i % 8 == 4:
            t = [SBOX[b] for b in t]
        w.append([w[i - 8][j] ^ t[j] for j in range(4)])
    return [bytes(b for word in w[r * 4:r * 4 + 4] for b in word) for r in range(15)]


def _encrypt_block(rk, block: bytes) -> bytes:
    s = [block[i] ^ rk[0][i] for i in range(16)]
    for rnd in range(1, 15):
        s = [SBOX[b] for b in s]
        s = [s[4 * ((c + r) % 4) + r] for c in range(4) for r in range(4)]
        if rnd != 14:
            ns = []
            for c in range(4):
                a0, a1, a2, a3 = s[4 * c:4 * c + 4]
                x0, x1, x2, x3 = _xt(a0), _xt(a1), _xt(a2), _xt(a3)
                ns += [x0 ^ x1 ^ a1 ^ a2 ^ a3,
                       a0 ^ x1 ^ x2 ^ a2 ^ a3,
                       a0 ^ a1 ^ x2 ^ x3 ^ a3,
                       x0 ^ a0 ^ a1 ^ a2 ^ x3]
            s = ns
        s = [s[i] ^ rk[rnd][i] for i in range(16)]
    return bytes(s)


def aes_cbc_encrypt(key: bytes, iv: bytes, data: bytes) -> bytes:
    assert len(data) % 16 == 0, "CBC 需要 16 字节对齐（调用方补零）"
    rk = _expand_key(key)
    prev, out = iv, bytearray()
    for off in range(0, len(data), 16):
        blk = bytes(a ^ b for a, b in zip(data[off:off + 16], prev))
        prev = _encrypt_block(rk, blk)
        out += prev
    return bytes(out)


def c_array(data: bytes) -> str:
    return "\n".join("  " + " ".join(f"0x{b:02X}," for b in data[i:i + 16])
                     for i in range(0, len(data), 16))


# ---------- 密钥拆段存放（4×8，中间塞干扰）----------
# 密钥不连续存放：32 个字节按 slot(i) 打散进一张 256 字节的池子，池里其余是干扰字节。
# 为什么这么做：连续 32 字节可以被"滑动窗口 + 试解"扫出来（实测 0.3 秒就爆破掉了）；
# 打散之后，想还原就得先逆出 slot 公式和掩码，不能靠扫。
POOL = 256
SLOT_A, SLOT_B = 29, 17          # slot(i) = (i*29 + 17) % 256；29 与 256 互质，铺满不重复


def slot(i: int) -> int:
    return (i * SLOT_A + SLOT_B) % POOL


pool = bytearray(sm64(0x900 + j) & 0xFF for j in range(POOL))     # 先铺满干扰字节
for i in range(32):
    pool[slot(i)] = KEY[i] ^ (sm64(0x1000 + i) & 0xFF)            # 真字节按掩码塞进去
pool = bytes(pool)

parts = [
    "/* 自动生成：python tools/embed_assets.py —— 请勿手改；源头在 web/ 内嵌清单（FILES，现 13 项）。",
    " * 每份资源 = 前 16 字节 IV + AES-256-CBC( 按资源名派生的掩码流异或(gzip(源文件)) )：",
    " * 两层，解开一层还有一层；密钥本身拆成 4 段分开放，段号与掩码见 src/webcrypt.c。 */",
    '#include "webassets.h"',
    "#include <stddef.h>",
    "",
    "/* AES-256 密钥池：32 个真字节按 slot(i)=(i*29+17)%256 打散在 256 字节里，其余是干扰字节。",
    " * 位置公式与掩码在 src/webcrypt.c —— 想还原得先逆那几行，不能靠扫。 */",
    "const unsigned char ds_key_pool[256] = {",
    c_array(pool),
    "};",
    "",
]

emits, manifest = [], {}
for fname, sym in FILES:
    raw = (WEB / fname).read_bytes()
    gz = gzip.compress(raw, 9, mtime=0)
    seed = fnv1a32(fname.encode())
    layer2 = mask_stream(gz, seed)                          # 第二层：按资源名派生掩码
    iv = hashlib.sha256(b"iv:" + fname.encode() + KEY).digest()[:16]
    padded = layer2 + b"\x00" * ((-len(layer2)) % 16)
    blob = iv + aes_cbc_encrypt(KEY, iv, padded)
    print(f"  embed {fname} {len(raw)} -> gzip {len(gz)} -> mask -> aes {len(blob)} bytes (seed={seed})")
    parts.append(f"static const unsigned char {sym}_data[] = {{\n{c_array(blob)}\n}};\n")
    emits.append(f'  {{ "/{fname}", {sym}_data, sizeof({sym}_data), {len(gz)}, {seed}, {fnv1a32(gz)} }},')
    manifest[fname] = {"gz_len": len(gz), "fnv1a32": fnv1a32(gz), "raw_len": len(raw),
                       "seed": seed}

parts.append("const WebAsset ds_web_assets[] = {\n" + "\n".join(emits) + "\n  { NULL, NULL, 0, 0, 0, 0 },\n};\n")
# 内容没变就不落盘：web/ 没改时 webassets.c 的 mtime 不动，增量编译才能真正跳过
# 这个 6900 行的大文件（否则每次构建都重编它，.o 规则形同虚设）。产物本身字节级可复现
# （gzip mtime=0 + 文件名派生种子），所以"内容相同"就能保证"构建结果相同"。
new_out = "\n".join(parts)
if not OUT.exists() or OUT.read_text(encoding="utf-8") != new_out:
    OUT.write_text(new_out, encoding="utf-8", newline="\n")
    print(f"written {OUT}")
else:
    print(f"unchanged {OUT}")
new_manifest = json.dumps(manifest, indent=2, sort_keys=True) + "\n"
if not MANIFEST.exists() or MANIFEST.read_text(encoding="utf-8") != new_manifest:
    MANIFEST.write_text(new_manifest, encoding="utf-8", newline="\n")
    print(f"written {MANIFEST}")
else:
    print(f"unchanged {MANIFEST}")
