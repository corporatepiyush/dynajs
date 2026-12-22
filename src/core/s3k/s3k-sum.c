#include <string.h>

#include "../dyn-s3k.h"
#include "../dyn-codec.h"

typedef struct {
    const char* name;
    const char* header;
    const char* xml;
    uint8_t len, hash;
} s3k_algo_t;

static const s3k_algo_t S3K_ALGOS[S3K_SUM_COUNT] = {
    [S3K_SUM_NONE] = { "", "", "", 0, 0 },
    [S3K_SUM_CRC32] = { "CRC32", "x-amz-checksum-crc32", "ChecksumCRC32", 4, 0 },
    [S3K_SUM_CRC32C] = { "CRC32C", "x-amz-checksum-crc32c", "ChecksumCRC32C", 4, 0 },
    [S3K_SUM_CRC64NVME] = { "CRC64NVME", "x-amz-checksum-crc64nvme", "ChecksumCRC64NVME", 8, 0 },
    [S3K_SUM_SHA1] = { "SHA1", "x-amz-checksum-sha1", "ChecksumSHA1", 20, DYN_HASH_SHA1 },
    [S3K_SUM_SHA256] = { "SHA256", "x-amz-checksum-sha256", "ChecksumSHA256", 32, DYN_HASH_SHA256 },
};

static const s3k_algo_t* s3k_algo(int algo)
{
    return &S3K_ALGOS[algo > 0 && algo < S3K_SUM_COUNT ? algo : 0];
}

const char* s3k_sum_name(int algo) { return s3k_algo(algo)->name; }
const char* s3k_sum_header(int algo) { return s3k_algo(algo)->header; }
const char* s3k_sum_xml(int algo) { return s3k_algo(algo)->xml; }
size_t s3k_sum_b64_len(int algo) { return dyn_codec_base64_encode_cap(s3k_algo(algo)->len); }

int s3k_sum_by_name(const char* s, size_t n)
{
    int a;
    for (a = 1; a < S3K_SUM_COUNT; a++) {
        const char* name = S3K_ALGOS[a].name;
        size_t i;
        if (strlen(name) != n)
            continue;
        for (i = 0; i < n; i++) {
            char c = s[i];
            if ((c >= 'a' && c <= 'z' ? (char)(c - 32) : c) != name[i])
                break;
        }
        if (i == n)
            return a;
    }
    return S3K_SUM_NONE;
}

void s3k_sum_init(s3k_sum_t* c, int algo)
{
    c->algo = algo;
    c->crc32 = 0;
    c->crc64 = 0;
    if (s3k_algo(algo)->hash)
        dyn_hash_init(&c->h, dyn_hash_algo_by_id((dyn_hash_algo_id)s3k_algo(algo)->hash));
}

void s3k_sum_update(s3k_sum_t* c, const uint8_t* p, size_t n)
{
    switch (c->algo) {
    case S3K_SUM_CRC32:
        c->crc32 = dyn_crc32_update(c->crc32, p, n);
        break;
    case S3K_SUM_CRC32C:
        c->crc32 = dyn_crc32c_update(c->crc32, p, n);
        break;
    case S3K_SUM_CRC64NVME:
        c->crc64 = dyn_crc64nvme_update(c->crc64, p, n);
        break;
    case S3K_SUM_SHA1:
    case S3K_SUM_SHA256:
        dyn_hash_update(&c->h, p, n);
        break;
    default:
        break;
    }
}

size_t s3k_sum_final(s3k_sum_t* c, uint8_t out[S3K_SUM_MAX])
{
    size_t len = s3k_algo(c->algo)->len, i;
    if (c->algo == S3K_SUM_SHA1 || c->algo == S3K_SUM_SHA256) {
        dyn_hash_final(&c->h, out);
    } else {
        uint64_t v = c->algo == S3K_SUM_CRC64NVME ? c->crc64 : c->crc32;
        for (i = 0; i < len; i++)
            out[i] = (uint8_t)(v >> (8 * (len - 1 - i)));
    }
    return len;
}

void s3k_sum_b64(s3k_sum_t* c, char out[S3K_SUM_B64_MAX])
{
    uint8_t d[S3K_SUM_MAX];
    size_t n = s3k_sum_final(c, d);
    out[dyn_codec_base64_encode(d, n, out)] = 0;
}
