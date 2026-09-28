#include "strmask.h"
#include <stdint.h>

/* 与 tools/gen_strblob.py 的 MASK_SEED 一致 */
#define DS_MASK_SEED 0x5A17C0DE7ULL

static uint64_t ds_sm64(uint64_t z)
{
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void ds_unmask(const unsigned char *enc, unsigned len, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!enc) { out[0] = 0; return; }
    size_t n = len < cap - 1 ? len : cap - 1;
    uint64_t ctr = DS_MASK_SEED;
    for (size_t i = 0; i < n; i++) {
        out[i] = (char)(enc[i] ^ (unsigned char)(ds_sm64(ctr) & 0xFF));
        ctr++;
    }
    out[n] = 0;
}

const char *ds_unmask_str(const unsigned char *enc, unsigned len, char *buf, size_t cap)
{
    ds_unmask(enc, len, buf, cap);
    return buf;
}
