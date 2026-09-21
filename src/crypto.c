/* 可移植密码学：SHA-256 + AES-256-CBC 解密 + 安全擦除。
 *
 * 为什么自己写而不是用平台库：原来 Windows 侧走 BCrypt、POSIX 侧本来得另找 OpenSSL 或
 * mbedTLS。与其维护两条实现（其中一条在本机根本编译不了），不如让**全平台共用这一份 C**——
 * 代价是几百行密码学代码，收益是：Windows 上那整套断言（含内嵌资源加解密往返、树摘要
 * 一致性）一旦全绿，就等于这份实现在 macOS/Linux 上也验过了。这是这个项目里"用测试换可移植性"
 * 最划算的一处。
 *
 * 实现按 FIPS-197 与 FIPS-180-4 直译，没有做任何"聪明"的优化：解密一份几十 KB 的界面资源，
 * 表查法足够快，可读性远比速度重要（这里最怕的是写错一位而没人发现）。
 */
#include "plat.h"
#include <string.h>

/* ==================== 安全擦除 ==================== */
/* 用 volatile 函数指针逼编译器真的写下去：直接 memset 会被当成"死存储"优化掉 */
void plat_secure_zero(void *p, size_t n)
{
    static void *(*const volatile memset_ptr)(void *, int, size_t) = memset;
    if (p && n) memset_ptr(p, 0, n);
}

/* ==================== SHA-256 ==================== */
static const uint32_t K256[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const unsigned char *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void plat_sha256(const void *data, size_t len, unsigned char out[32])
{
    uint32_t h[8] = { 0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                      0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u };
    const unsigned char *p = (const unsigned char *)data;
    size_t full = len / 64;
    for (size_t i = 0; i < full; i++) sha256_block(h, p + i * 64);

    /* 尾巴 + 0x80 + 长度（比特）。缓冲固定 128 字节，够放"最后一块 + 补位块"两种情况 */
    unsigned char tail[128];
    size_t rem = len - full * 64;
    memset(tail, 0, sizeof tail);
    if (rem) memcpy(tail, p + full * 64, rem);
    tail[rem] = 0x80;
    size_t tail_len = (rem < 56) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8u;
    for (int i = 0; i < 8; i++) tail[tail_len - 1 - i] = (unsigned char)(bits >> (8 * i));
    sha256_block(h, tail);
    if (tail_len == 128) sha256_block(h, tail + 64);

    for (int i = 0; i < 8; i++) {
        out[i * 4]     = (unsigned char)(h[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(h[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(h[i] >> 8);
        out[i * 4 + 3] = (unsigned char)(h[i]);
    }
}

/* ==================== AES-256 ==================== */
static const unsigned char SBOX[256] = {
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
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

/* 逆 S 盒由 S 盒反查生成：少手抄 256 个字节，就少一处抄错的机会 */
static unsigned char INV_SBOX[256];
static int inv_sbox_ready = 0;

static void inv_sbox_init(void)
{
    if (inv_sbox_ready) return;
    for (int i = 0; i < 256; i++) INV_SBOX[SBOX[i]] = (unsigned char)i;
    inv_sbox_ready = 1;
}

/* GF(2^8) 乘法（模 x^8+x^4+x^3+x+1 = 0x11B），只做逆 MixColumns 需要的常数 */
static unsigned char gmul(unsigned char a, unsigned char b)
{
    unsigned char r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) r ^= a;
        unsigned char hi = (unsigned char)(a & 0x80);
        a = (unsigned char)(a << 1);
        if (hi) a ^= 0x1B;
        b = (unsigned char)(b >> 1);
    }
    return r;
}

/* AES-256 密钥扩展：Nk=8、Nr=14、共 60 个 32 位字 */
static void aes256_expand(const unsigned char key[32], uint32_t w[60])
{
    static const unsigned char RCON[8] = { 0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40 };
    for (int i = 0; i < 8; i++)
        w[i] = ((uint32_t)key[i * 4] << 24) | ((uint32_t)key[i * 4 + 1] << 16) |
               ((uint32_t)key[i * 4 + 2] << 8) | (uint32_t)key[i * 4 + 3];
    for (int i = 8; i < 60; i++) {
        uint32_t t = w[i - 1];
        if (i % 8 == 0) {
            t = (t << 8) | (t >> 24);                      /* RotWord */
            t = ((uint32_t)SBOX[(t >> 24) & 0xFF] << 24) | /* SubWord */
                ((uint32_t)SBOX[(t >> 16) & 0xFF] << 16) |
                ((uint32_t)SBOX[(t >> 8) & 0xFF] << 8) |
                ((uint32_t)SBOX[t & 0xFF]);
            t ^= (uint32_t)RCON[i / 8] << 24;
        } else if (i % 8 == 4) {
            t = ((uint32_t)SBOX[(t >> 24) & 0xFF] << 24) | /* AES-256 独有的那一步 */
                ((uint32_t)SBOX[(t >> 16) & 0xFF] << 16) |
                ((uint32_t)SBOX[(t >> 8) & 0xFF] << 8) |
                ((uint32_t)SBOX[t & 0xFF]);
        }
        w[i] = w[i - 8] ^ t;
    }
}

/* 状态按列优先排布：st[r + 4c]，正好与输入字节顺序一致（第 i 字节 = 行 i%4、列 i/4） */
static void add_round_key(unsigned char st[16], const uint32_t w[60], int round)
{
    for (int j = 0; j < 16; j++) {
        uint32_t kw = w[round * 4 + j / 4];
        st[j] ^= (unsigned char)(kw >> (24 - 8 * (j % 4)));
    }
}

static void inv_shift_rows(unsigned char st[16])
{
    unsigned char t[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            t[r + 4 * c] = st[r + 4 * ((c - r + 4) % 4)];
    memcpy(st, t, 16);
}

static void inv_sub_bytes(unsigned char st[16])
{
    for (int i = 0; i < 16; i++) st[i] = INV_SBOX[st[i]];
}

static void inv_mix_columns(unsigned char st[16])
{
    for (int c = 0; c < 4; c++) {
        unsigned char *s = st + 4 * c;
        unsigned char a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3];
        s[0] = (unsigned char)(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        s[1] = (unsigned char)(gmul(a0, 9)  ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        s[2] = (unsigned char)(gmul(a0, 13) ^ gmul(a1, 9)  ^ gmul(a2, 14) ^ gmul(a3, 11));
        s[3] = (unsigned char)(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9)  ^ gmul(a3, 14));
    }
}

/* 单块解密（等价逆密码，FIPS-197 §5.3.5） */
static void aes256_decrypt_block(const uint32_t w[60], const unsigned char in[16], unsigned char out[16])
{
    unsigned char st[16];
    memcpy(st, in, 16);
    add_round_key(st, w, 14);
    for (int round = 13; round >= 1; round--) {
        inv_shift_rows(st);
        inv_sub_bytes(st);
        add_round_key(st, w, round);
        inv_mix_columns(st);
    }
    inv_shift_rows(st);
    inv_sub_bytes(st);
    add_round_key(st, w, 0);
    memcpy(out, st, 16);
}

int plat_aes256_cbc_decrypt(const unsigned char key[32], const unsigned char iv[16],
                            const unsigned char *ct, size_t ctlen, unsigned char *out)
{
    if (!key || !iv || !ct || !out || ctlen == 0 || (ctlen % 16) != 0) return 0;
    inv_sbox_init();
    uint32_t w[60];
    aes256_expand(key, w);

    unsigned char prev[16], blk[16];
    memcpy(prev, iv, 16);
    for (size_t off = 0; off < ctlen; off += 16) {
        aes256_decrypt_block(w, ct + off, blk);
        for (int i = 0; i < 16; i++) out[off + (size_t)i] = (unsigned char)(blk[i] ^ prev[i]);
        memcpy(prev, ct + off, 16);   /* 链式：下一块的 IV 就是本块密文 */
    }
    plat_secure_zero(w, sizeof w);
    plat_secure_zero(blk, sizeof blk);
    plat_secure_zero(prev, sizeof prev);
    return 1;
}
