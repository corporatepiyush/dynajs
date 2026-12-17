#include "imgk-int.h"
#include "../svg/svg-int.h"

#include <stdio.h>

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} ImgkBuf;

static int buf_grow(ImgkBuf* b, size_t need)
{
    if (need <= b->cap)
        return IMGK_OK;
    size_t ncap = b->cap ? b->cap : 4096u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u)
            return IMGK_ERR_NOMEM;
        ncap *= 2u;
    }
    uint8_t* p = (uint8_t*)realloc(b->data, ncap);
    if (!p)
        return IMGK_ERR_NOMEM;
    b->data = p;
    b->cap = ncap;
    return IMGK_OK;
}

static int buf_append(ImgkBuf* b, const void* src, size_t n)
{
    if (n == 0)
        return IMGK_OK;
    if (b->len > SIZE_MAX - n)
        return IMGK_ERR_NOMEM;
    int rc = buf_grow(b, b->len + n);
    if (rc != IMGK_OK)
        return rc;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return IMGK_OK;
}

static int buf_put_u8(ImgkBuf* b, uint8_t v)
{
    return buf_append(b, &v, 1);
}

static int buf_put_u16be(ImgkBuf* b, uint16_t v)
{
    uint8_t tmp[2];
    imgk_wr_u16be(tmp, v);
    return buf_append(b, tmp, 2);
}

static int buf_put_u32be(ImgkBuf* b, uint32_t v)
{
    uint8_t tmp[4];
    imgk_wr_u32be(tmp, v);
    return buf_append(b, tmp, 4);
}

void imgk_img_free(imgk_img_t* img)
{
    if (!img)
        return;
    free(img->data);
    memset(img, 0, sizeof(*img));
}

void imgk_meta_free(imgk_meta_t* meta)
{
    if (!meta)
        return;
    free(meta->exif);
    free(meta->icc);
    memset(meta, 0, sizeof(*meta));
}

void imgk_meta_copy(imgk_meta_t* dst, const imgk_meta_t* src)
{
    if (!dst || !src)
        return;
    imgk_meta_free(dst);
    *dst = *src;
    dst->exif = NULL;
    dst->icc = NULL;
    if (src->exif && src->exif_len > 0 && src->exif_len <= IMGK_MAX_META_BYTES) {
        dst->exif = (uint8_t*)malloc(src->exif_len);
        if (dst->exif)
            memcpy(dst->exif, src->exif, src->exif_len);
        else
            dst->exif_len = 0;
    } else {
        dst->exif_len = 0;
    }
    if (src->icc && src->icc_len > 0 && src->icc_len <= IMGK_MAX_META_BYTES) {
        dst->icc = (uint8_t*)malloc(src->icc_len);
        if (dst->icc)
            memcpy(dst->icc, src->icc, src->icc_len);
        else
            dst->icc_len = 0;
    } else {
        dst->icc_len = 0;
    }
}

const char* imgk_format_name(imgk_format_t fmt)
{
    switch (fmt) {
    case IMGK_FMT_PNG:  return "png";
    case IMGK_FMT_JPEG: return "jpeg";
    case IMGK_FMT_WEBP: return "webp";
    case IMGK_FMT_GIF:  return "gif";
    case IMGK_FMT_BMP:  return "bmp";
    case IMGK_FMT_TIFF: return "tiff";
    case IMGK_FMT_AVIF: return "avif";
    case IMGK_FMT_RAW:  return "raw";
    case IMGK_FMT_UNKNOWN:
    default:            return "unknown";
    }
}

imgk_format_t imgk_format_from_name(const char* name)
{
    if (!name)
        return IMGK_FMT_UNKNOWN;
    if (strcmp(name, "png") == 0) return IMGK_FMT_PNG;
    if (strcmp(name, "jpeg") == 0 || strcmp(name, "jpg") == 0) return IMGK_FMT_JPEG;
    if (strcmp(name, "webp") == 0) return IMGK_FMT_WEBP;
    if (strcmp(name, "gif") == 0) return IMGK_FMT_GIF;
    if (strcmp(name, "bmp") == 0) return IMGK_FMT_BMP;
    if (strcmp(name, "tiff") == 0 || strcmp(name, "tif") == 0) return IMGK_FMT_TIFF;
    if (strcmp(name, "avif") == 0) return IMGK_FMT_AVIF;
    if (strcmp(name, "raw") == 0) return IMGK_FMT_RAW;
    return IMGK_FMT_UNKNOWN;
}

const char* imgk_colorspace_name(imgk_colorspace_t cs)
{
    switch (cs) {
    case IMGK_CS_SRGB:       return "srgb";
    case IMGK_CS_LINEAR_RGB: return "linear-rgb";
    case IMGK_CS_GRAYSCALE:  return "grayscale";
    case IMGK_CS_CMYK:       return "cmyk";
    case IMGK_CS_CIELAB:     return "lab";
    case IMGK_CS_HSL:        return "hsl";
    default:                 return "srgb";
    }
}

imgk_colorspace_t imgk_colorspace_from_name(const char* name)
{
    if (!name)
        return IMGK_CS_SRGB;
    if (strcmp(name, "srgb") == 0 || strcmp(name, "rgb") == 0) return IMGK_CS_SRGB;
    if (strcmp(name, "linear-rgb") == 0 || strcmp(name, "linear") == 0 || strcmp(name, "scrgb") == 0)
        return IMGK_CS_LINEAR_RGB;
    if (strcmp(name, "grayscale") == 0 || strcmp(name, "b-w") == 0 || strcmp(name, "gray") == 0)
        return IMGK_CS_GRAYSCALE;
    if (strcmp(name, "cmyk") == 0) return IMGK_CS_CMYK;
    if (strcmp(name, "lab") == 0 || strcmp(name, "cielab") == 0) return IMGK_CS_CIELAB;
    if (strcmp(name, "hsl") == 0) return IMGK_CS_HSL;
    return IMGK_CS_SRGB;
}

imgk_format_t imgk_detect(const uint8_t* buf, size_t len)
{
    if (!buf || len < 4)
        return IMGK_FMT_UNKNOWN;
    if (len >= 8 && memcmp(buf, "\x89PNG\r\n\x1a\n", 8) == 0)
        return IMGK_FMT_PNG;
    if (buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)
        return IMGK_FMT_JPEG;
    if (len >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WEBP", 4) == 0)
        return IMGK_FMT_WEBP;
    if (len >= 6 && (memcmp(buf, "GIF87a", 6) == 0 || memcmp(buf, "GIF89a", 6) == 0))
        return IMGK_FMT_GIF;
    if (len >= 14 && buf[0] == 'B' && buf[1] == 'M')
        return IMGK_FMT_BMP;
    if (len >= 4 && ((buf[0] == 'I' && buf[1] == 'I' && buf[2] == 42 && buf[3] == 0)
        || (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0 && buf[3] == 42)))
        return IMGK_FMT_TIFF;
    if (len >= 12 && memcmp(buf + 4, "ftyp", 4) == 0) {
        if (memcmp(buf + 8, "avif", 4) == 0 || memcmp(buf + 8, "avis", 4) == 0)
            return IMGK_FMT_AVIF;
        if (memcmp(buf + 8, "mif1", 4) == 0 && len >= 24) {
            for (size_t i = 16; i + 4 <= len && i < 64; i += 4) {
                if (memcmp(buf + i, "avif", 4) == 0 || memcmp(buf + i, "avis", 4) == 0)
                    return IMGK_FMT_AVIF;
            }
        }
    }
    return IMGK_FMT_UNKNOWN;
}

static uint16_t exif_u16(const uint8_t* p, int be)
{
    return be ? imgk_rd_u16be(p) : imgk_rd_u16le(p);
}

static uint32_t exif_u32(const uint8_t* p, int be)
{
    return be ? imgk_rd_u32be(p) : imgk_rd_u32le(p);
}

static void exif_copy_ascii(const uint8_t* tiff, size_t tlen, uint32_t count, uint32_t val_off,
                            const uint8_t* inline_ptr, char* out, size_t out_sz)
{
    if (!out || out_sz == 0 || count == 0)
        return;
    const uint8_t* src = NULL;
    size_t copy_n = count;
    if (count <= 4) {
        src = inline_ptr;
    } else if ((uint64_t)val_off < tlen && (uint64_t)count <= tlen - val_off) {
        src = tiff + val_off;
    } else {
        return;
    }
    if (copy_n >= out_sz)
        copy_n = out_sz - 1u;
    memcpy(out, src, copy_n);
    out[copy_n] = '\0';
    while (copy_n > 0 && (out[copy_n - 1] == '\0' || out[copy_n - 1] == ' '))
        out[--copy_n] = '\0';
}

int imgk_parse_exif_ifd(const uint8_t* exif, size_t len, imgk_meta_t* meta)
{
    if (!exif || !meta || len < 8)
        return IMGK_ERR_INVAL;
    const uint8_t* tiff = exif;
    size_t tlen = len;
    if (len >= 6 && memcmp(exif, "Exif\0\0", 6) == 0) {
        tiff = exif + 6;
        tlen = len - 6;
    }
    if (tlen < 8)
        return IMGK_ERR_FORMAT;
    int be = 0;
    if (tiff[0] == 'I' && tiff[1] == 'I')
        be = 0;
    else if (tiff[0] == 'M' && tiff[1] == 'M')
        be = 1;
    else
        return IMGK_ERR_FORMAT;
    if (exif_u16(tiff + 2, be) != 42u)
        return IMGK_ERR_FORMAT;
    uint32_t ifd0 = exif_u32(tiff + 4, be);
    if ((uint64_t)ifd0 + 2u > tlen)
        return IMGK_ERR_FORMAT;
    uint16_t nent = exif_u16(tiff + ifd0, be);
    if (nent > 256u)
        nent = 256u;
    size_t pos = (size_t)ifd0 + 2u;
    for (uint16_t i = 0; i < nent && pos + 12u <= tlen; i++, pos += 12u) {
        const uint8_t* e = tiff + pos;
        uint16_t tag = exif_u16(e, be);
        uint16_t typ = exif_u16(e + 2, be);
        uint32_t cnt = exif_u32(e + 4, be);
        uint32_t voff = exif_u32(e + 8, be);
        if (tag == 274u && (typ == 3u || typ == 4u) && cnt >= 1u) {
            uint32_t ori = (typ == 3u) ? exif_u16(e + 8, be) : voff;
            if (ori >= 1u && ori <= 8u)
                meta->orientation = ori;
        } else if (tag == 271u && typ == 2u) {
            exif_copy_ascii(tiff, tlen, cnt, voff, e + 8, meta->make, sizeof(meta->make));
        } else if (tag == 272u && typ == 2u) {
            exif_copy_ascii(tiff, tlen, cnt, voff, e + 8, meta->model, sizeof(meta->model));
        } else if (tag == 305u && typ == 2u) {
            exif_copy_ascii(tiff, tlen, cnt, voff, e + 8, meta->software, sizeof(meta->software));
        } else if (tag == 306u && typ == 2u) {
            exif_copy_ascii(tiff, tlen, cnt, voff, e + 8, meta->datetime, sizeof(meta->datetime));
        } else if (tag == 282u && typ == 5u && cnt >= 1u && (uint64_t)voff + 8u <= tlen) {
            uint32_t num = exif_u32(tiff + voff, be);
            uint32_t den = exif_u32(tiff + voff + 4u, be);
            if (den > 0)
                meta->density = (double)num / (double)den;
        }
    }
    return IMGK_OK;
}

static int png_append_chunk(ImgkBuf* b, const char type[4], const uint8_t* data, uint32_t len)
{
    uint8_t hdr[8];
    imgk_wr_u32be(hdr, len);
    memcpy(hdr + 4, type, 4);
    int rc = buf_append(b, hdr, 8);
    if (rc != IMGK_OK)
        return rc;
    if (len > 0 && data) {
        rc = buf_append(b, data, len);
        if (rc != IMGK_OK)
            return rc;
    }
    uint32_t crc = dyn_crc32_update(0u, (const uint8_t*)type, 4);
    if (len > 0 && data)
        crc = dyn_crc32_update(crc, data, len);
    return buf_put_u32be(b, crc);
}

static int png_probe_chunks(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    if (len < 33 || memcmp(buf, "\x89PNG\r\n\x1a\n", 8) != 0)
        return IMGK_ERR_FORMAT;
    meta->format = IMGK_FMT_PNG;
    meta->is_lossless = 1;
    meta->pages = 1;
    meta->orientation = 1;
    meta->colorspace = IMGK_CS_SRGB;

    size_t pos = 8;
    int got_ihdr = 0;
    while (pos + 12u <= len) {
        uint32_t clen = imgk_rd_u32be(buf + pos);
        const uint8_t* ctype = buf + pos + 4u;
        pos += 8u;
        if ((uint64_t)clen + 4u > len - pos)
            return IMGK_ERR_FORMAT;
        const uint8_t* cdata = buf + pos;
        if (memcmp(ctype, "IHDR", 4) == 0) {
            if (clen < 13u)
                return IMGK_ERR_FORMAT;
            meta->width = imgk_rd_u32be(cdata);
            meta->height = imgk_rd_u32be(cdata + 4);
            if (imgk_check_dims(meta->width, meta->height) != IMGK_OK)
                return IMGK_ERR_LIMIT;
            meta->depth = cdata[8];
            uint8_t ct = cdata[9];
            if (ct == 0) {
                meta->channels = 1;
                meta->has_alpha = 0;
                meta->colorspace = IMGK_CS_GRAYSCALE;
            } else if (ct == 2) {
                meta->channels = 3;
                meta->has_alpha = 0;
            } else if (ct == 3) {
                meta->channels = 3;
                meta->has_alpha = 1;
            } else if (ct == 4) {
                meta->channels = 2;
                meta->has_alpha = 1;
                meta->colorspace = IMGK_CS_GRAYSCALE;
            } else if (ct == 6) {
                meta->channels = 4;
                meta->has_alpha = 1;
            } else {
                return IMGK_ERR_FORMAT;
            }
            got_ihdr = 1;
        } else if (memcmp(ctype, "pHYs", 4) == 0 && clen == 9u) {
            uint32_t ppux = imgk_rd_u32be(cdata);
            if (cdata[8] == 1u && ppux > 0)
                meta->density = (double)ppux * 0.0254;
        } else if (memcmp(ctype, "eXIf", 4) == 0 && clen > 0 && clen <= IMGK_MAX_META_BYTES && !meta->exif) {
            meta->exif = (uint8_t*)malloc(clen);
            if (meta->exif) {
                memcpy(meta->exif, cdata, clen);
                meta->exif_len = clen;
                imgk_parse_exif_ifd(meta->exif, meta->exif_len, meta);
            }
        } else if (memcmp(ctype, "iCCP", 4) == 0 && clen > 2 && clen <= IMGK_MAX_META_BYTES && !meta->icc) {
            size_t nul = 0;
            while (nul < clen && nul < 80u && cdata[nul] != 0)
                nul++;
            if (nul + 2u < clen && cdata[nul] == 0 && cdata[nul + 1u] == 0) {
                dyn_outbuf_t ob = { 0 };
                ob.limit = IMGK_MAX_META_BYTES;
                if (dyn_zlib_inflate(cdata + nul + 2u, clen - (nul + 2u), &ob) == 0
                    && ob.buf && ob.len > 0 && ob.len <= IMGK_MAX_META_BYTES) {
                    meta->icc = ob.buf;
                    meta->icc_len = ob.len;
                } else {
                    free(ob.buf);
                }
            }
        } else if (memcmp(ctype, "IEND", 4) == 0) {
            break;
        }
        pos += (size_t)clen + 4u;
    }
    return got_ihdr ? IMGK_OK : IMGK_ERR_FORMAT;
}

static uint8_t png_paeth(uint8_t a, uint8_t b, uint8_t c)
{
    int p = (int)a + (int)b - (int)c;
    int pa = p - (int)a; if (pa < 0) pa = -pa;
    int pb = p - (int)b; if (pb < 0) pb = -pb;
    int pc = p - (int)c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int png_encode_img(const imgk_img_t* img, const imgk_encode_opts_t* opts,
                          uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    uint32_t ch = img->channels;
    uint8_t color_type = 6;
    if (ch == 1) color_type = 0;
    else if (ch == 2) color_type = 4;
    else if (ch == 3) color_type = 2;
    else if (ch == 4) color_type = 6;
    else return IMGK_ERR_INVAL;

    if ((size_t)img->width > (SIZE_MAX - 1u) / ch)
        return IMGK_ERR_NOMEM;
    size_t row_bytes = (size_t)img->width * ch;
    size_t filt_row = row_bytes + 1u;
    if ((size_t)img->height > SIZE_MAX / filt_row)
        return IMGK_ERR_NOMEM;
    size_t raw_sz = (size_t)img->height * filt_row;
    uint8_t* filtered = NULL;
    rc = imgk_alloc_bytes(raw_sz, 1, 0, (void**)&filtered);
    if (rc != IMGK_OK)
        return rc;
    uint8_t* cand = NULL;
    rc = imgk_alloc_bytes(row_bytes, 1, 0, (void**)&cand);
    if (rc != IMGK_OK) {
        free(filtered);
        return rc;
    }

    for (uint32_t y = 0; y < img->height; y++) {
        const uint8_t* row = img->data + (size_t)y * row_bytes;
        const uint8_t* prev = y > 0 ? img->data + (size_t)(y - 1u) * row_bytes : NULL;
        uint8_t* dst = filtered + (size_t)y * filt_row;
        size_t head = ch < row_bytes ? ch : row_bytes;

        uint64_t best_sad = 0;
        uint8_t best_f = 0;
        for (size_t i = 0; i < row_bytes; i++) {
            uint8_t v = row[i];
            cand[i] = v;
            int8_t sv = (int8_t)v;
            best_sad += (uint64_t)(sv < 0 ? -sv : sv);
        }
        memcpy(dst + 1, cand, row_bytes);

        if (best_sad != 0) {
            uint64_t sad = 0;
            for (size_t i = 0; i < head; i++) {
                uint8_t v = row[i];
                cand[i] = v;
                int8_t sv = (int8_t)v;
                sad += (uint64_t)(sv < 0 ? -sv : sv);
            }
            for (size_t i = head; i < row_bytes; i++) {
                uint8_t v = (uint8_t)(row[i] - row[i - ch]);
                cand[i] = v;
                int8_t sv = (int8_t)v;
                sad += (uint64_t)(sv < 0 ? -sv : sv);
            }
            if (sad < best_sad) {
                best_sad = sad;
                best_f = 1;
                memcpy(dst + 1, cand, row_bytes);
            }
        }
        if (best_sad != 0) {
            uint64_t sad = 0;
            if (prev) {
                for (size_t i = 0; i < row_bytes; i++) {
                    uint8_t v = (uint8_t)(row[i] - prev[i]);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            } else {
                for (size_t i = 0; i < row_bytes; i++) {
                    uint8_t v = row[i];
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            }
            if (sad < best_sad) {
                best_sad = sad;
                best_f = 2;
                memcpy(dst + 1, cand, row_bytes);
            }
        }
        if (best_sad != 0) {
            uint64_t sad = 0;
            if (prev) {
                for (size_t i = 0; i < head; i++) {
                    uint8_t v = (uint8_t)(row[i] - prev[i] / 2u);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
                for (size_t i = head; i < row_bytes; i++) {
                    uint8_t v = (uint8_t)(row[i] - ((uint16_t)row[i - ch] + (uint16_t)prev[i]) / 2u);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            } else {
                for (size_t i = 0; i < head; i++) {
                    uint8_t v = row[i];
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
                for (size_t i = head; i < row_bytes; i++) {
                    uint8_t v = (uint8_t)(row[i] - row[i - ch] / 2u);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            }
            if (sad < best_sad) {
                best_sad = sad;
                best_f = 3;
                memcpy(dst + 1, cand, row_bytes);
            }
        }
        if (best_sad != 0) {
            uint64_t sad = 0;
            if (prev) {
                for (size_t i = 0; i < head; i++) {
                    uint8_t v = (uint8_t)(row[i] - prev[i]);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
                for (size_t i = head; i < row_bytes; i++) {
                    uint8_t v = (uint8_t)(row[i] - png_paeth(row[i - ch], prev[i], prev[i - ch]));
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            } else {
                for (size_t i = 0; i < head; i++) {
                    uint8_t v = row[i];
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
                for (size_t i = head; i < row_bytes; i++) {
                    uint8_t v = (uint8_t)(row[i] - row[i - ch]);
                    cand[i] = v;
                    int8_t sv = (int8_t)v;
                    sad += (uint64_t)(sv < 0 ? -sv : sv);
                }
            }
            if (sad < best_sad) {
                best_f = 4;
                memcpy(dst + 1, cand, row_bytes);
            }
        }
        dst[0] = best_f;
    }
    free(cand);

    int level = (opts && opts->compression_level >= 1 && opts->compression_level <= 9)
        ? opts->compression_level : 6;
    uint8_t* zbuf = NULL;
    size_t zlen = 0;
    int zrc = dyn_zlib_deflate(filtered, raw_sz, level, NULL, &zbuf, &zlen);
    free(filtered);
    if (zrc != 0 || !zbuf) {
        free(zbuf);
        return IMGK_ERR_NOMEM;
    }

    ImgkBuf out = { 0 };
    rc = buf_append(&out, "\x89PNG\r\n\x1a\n", 8);
    if (rc == IMGK_OK) {
        uint8_t ihdr[13];
        imgk_wr_u32be(ihdr, img->width);
        imgk_wr_u32be(ihdr + 4, img->height);
        ihdr[8] = 8;
        ihdr[9] = color_type;
        ihdr[10] = 0;
        ihdr[11] = 0;
        ihdr[12] = 0;
        rc = png_append_chunk(&out, "IHDR", ihdr, 13);
    }
    if (rc == IMGK_OK && opts && !opts->strip_metadata && opts->icc && opts->icc_len > 0) {
        uint8_t* zicc = NULL;
        size_t zicc_len = 0;
        if (dyn_zlib_deflate(opts->icc, opts->icc_len, 6, NULL, &zicc, &zicc_len) == 0 && zicc) {
            static const char prof_hdr[] = "ICC Profile\0\0";
            size_t cl = sizeof(prof_hdr) - 1u + zicc_len;
            if (cl <= UINT32_MAX) {
                uint8_t* tmp = (uint8_t*)malloc(cl);
                if (tmp) {
                    memcpy(tmp, prof_hdr, sizeof(prof_hdr) - 1u);
                    memcpy(tmp + sizeof(prof_hdr) - 1u, zicc, zicc_len);
                    rc = png_append_chunk(&out, "iCCP", tmp, (uint32_t)cl);
                    free(tmp);
                }
            }
        }
        free(zicc);
    }
    if (rc == IMGK_OK && opts && !opts->strip_metadata && opts->exif && opts->exif_len > 0) {
        const uint8_t* ex = opts->exif;
        size_t exl = opts->exif_len;
        if (exl >= 6 && memcmp(ex, "Exif\0\0", 6) == 0) {
            ex += 6;
            exl -= 6;
        }
        if (exl >= 8 && exl <= UINT32_MAX)
            rc = png_append_chunk(&out, "eXIf", ex, (uint32_t)exl);
    }
    if (rc == IMGK_OK) {
        size_t off = 0;
        while (off < zlen && rc == IMGK_OK) {
            size_t part = zlen - off;
            if (part > 1048576u)
                part = 1048576u;
            rc = png_append_chunk(&out, "IDAT", zbuf + off, (uint32_t)part);
            off += part;
        }
    }
    if (rc == IMGK_OK)
        rc = png_append_chunk(&out, "IEND", NULL, 0);
    free(zbuf);
    if (rc != IMGK_OK) {
        free(out.data);
        return rc;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return IMGK_OK;
}

static int jpeg_probe_markers(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    if (len < 4 || buf[0] != 0xFF || buf[1] != 0xD8)
        return IMGK_ERR_FORMAT;
    meta->format = IMGK_FMT_JPEG;
    meta->is_lossless = 0;
    meta->pages = 1;
    meta->orientation = 1;
    meta->colorspace = IMGK_CS_SRGB;

    uint8_t* icc_parts[256] = { 0 };
    size_t icc_lens[256] = { 0 };
    uint8_t icc_total = 0;
    int got_sof = 0;

    size_t pos = 2;
    while (pos + 2 <= len) {
        while (pos < len && buf[pos] != 0xFF)
            pos++;
        while (pos < len && buf[pos] == 0xFF)
            pos++;
        if (pos >= len)
            break;
        uint8_t m = buf[pos++];
        if (m == 0xD9 || m == 0xDA)
            break;
        if (m == 0x00 || (m >= 0xD0 && m <= 0xD7) || m == 0x01)
            continue;
        if (pos + 2 > len)
            break;
        uint16_t seglen = imgk_rd_u16be(buf + pos);
        if (seglen < 2 || pos + seglen > len)
            break;
        const uint8_t* seg = buf + pos + 2;
        size_t slen = (size_t)seglen - 2u;

        if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7)
            || (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
            if (slen >= 6) {
                meta->depth = seg[0];
                meta->height = imgk_rd_u16be(seg + 1);
                meta->width = imgk_rd_u16be(seg + 3);
                meta->channels = seg[5];
                if (imgk_check_dims(meta->width, meta->height) != IMGK_OK) {
                    for (int i = 0; i < 256; i++) free(icc_parts[i]);
                    return IMGK_ERR_LIMIT;
                }
                if (meta->channels == 1) meta->colorspace = IMGK_CS_GRAYSCALE;
                else if (meta->channels == 4) meta->colorspace = IMGK_CS_CMYK;
                else meta->colorspace = IMGK_CS_SRGB;
                got_sof = 1;
            }
        } else if (m == 0xE0 && slen >= 12 && memcmp(seg, "JFIF\0", 5) == 0) {
            uint8_t units = seg[7];
            uint16_t xd = imgk_rd_u16be(seg + 8);
            if (units == 1 && xd > 0) meta->density = (double)xd;
            else if (units == 2 && xd > 0) meta->density = (double)xd * 2.54;
        } else if (m == 0xE1 && slen >= 14 && memcmp(seg, "Exif\0\0", 6) == 0 && !meta->exif) {
            if (slen <= IMGK_MAX_META_BYTES) {
                meta->exif = (uint8_t*)malloc(slen);
                if (meta->exif) {
                    memcpy(meta->exif, seg, slen);
                    meta->exif_len = slen;
                    imgk_parse_exif_ifd(meta->exif, meta->exif_len, meta);
                }
            }
        } else if (m == 0xE2 && slen > 14 && memcmp(seg, "ICC_PROFILE\0", 12) == 0) {
            uint8_t seq = seg[12];
            uint8_t cnt = seg[13];
            if (seq >= 1 && cnt >= seq && !icc_parts[seq - 1u]) {
                icc_total = cnt;
                size_t pl = slen - 14u;
                icc_parts[seq - 1u] = (uint8_t*)malloc(pl ? pl : 1u);
                if (icc_parts[seq - 1u]) {
                    if (pl) memcpy(icc_parts[seq - 1u], seg + 14u, pl);
                    icc_lens[seq - 1u] = pl;
                }
            }
        }
        pos += seglen;
    }

    if (icc_total > 0 && !meta->icc) {
        size_t total_icc = 0;
        int ok = 1;
        for (uint8_t i = 0; i < icc_total; i++) {
            if (!icc_parts[i] || total_icc > IMGK_MAX_META_BYTES - icc_lens[i]) {
                ok = 0;
                break;
            }
            total_icc += icc_lens[i];
        }
        if (ok && total_icc > 0) {
            meta->icc = (uint8_t*)malloc(total_icc);
            if (meta->icc) {
                size_t off = 0;
                for (uint8_t i = 0; i < icc_total; i++) {
                    memcpy(meta->icc + off, icc_parts[i], icc_lens[i]);
                    off += icc_lens[i];
                }
                meta->icc_len = total_icc;
            }
        }
    }
    for (int i = 0; i < 256; i++)
        free(icc_parts[i]);
    return got_sof ? IMGK_OK : IMGK_ERR_FORMAT;
}

static const uint8_t jpeg_zz[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t std_luma_qt[64] = {
    16, 11, 10, 16, 24, 40, 51, 61,
    12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77,
    24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103, 99
};

static const uint8_t std_chroma_qt[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t std_dc_lum_nrcodes[16] = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };
static const uint8_t std_dc_lum_vals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t std_dc_chr_nrcodes[16] = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0 };
static const uint8_t std_dc_chr_vals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t std_ac_lum_nrcodes[16] = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125 };
static const uint8_t std_ac_lum_vals[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xA1,0x08,0x23,0x42,0xB1,0xC1,0x15,0x52,0xD1,0xF0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0A,0x16,0x17,0x18,0x19,0x1A,0x25,0x26,0x27,0x28,
    0x29,0x2A,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,
    0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,0xC4,0xC5,
    0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,0xE1,0xE2,
    0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
    0xF9,0xFA
};

static const uint8_t std_ac_chr_nrcodes[16] = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119 };
static const uint8_t std_ac_chr_vals[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xA1,0xB1,0xC1,0x09,0x23,0x33,0x52,0xF0,
    0x15,0x62,0x72,0xD1,0x0A,0x16,0x24,0x34,0xE1,0x25,0xF1,0x17,0x18,0x19,0x1A,0x26,
    0x27,0x28,0x29,0x2A,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,
    0xA6,0xA7,0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,
    0xC4,0xC5,0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,
    0xE2,0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
    0xF9,0xFA
};

typedef struct {
    uint16_t code[256];
    uint8_t len[256];
} JpegEncHuff;

typedef struct {
    ImgkBuf* out;
    uint32_t bitbuf;
    int bitcnt;
    int err;
} JpegBitW;

static void jenc_build_huff(const uint8_t nrcodes[16], const uint8_t* vals, JpegEncHuff* h)
{
    memset(h, 0, sizeof(*h));
    uint16_t code = 0;
    size_t k = 0;
    for (int bits = 1; bits <= 16; bits++) {
        uint8_t cnt = nrcodes[bits - 1];
        for (uint8_t j = 0; j < cnt; j++) {
            uint8_t sym = vals[k++];
            h->code[sym] = code;
            h->len[sym] = (uint8_t)bits;
            code++;
        }
        code <<= 1;
    }
}

static void jenc_put_bits(JpegBitW* bw, uint16_t bits, int nbits)
{
    if (bw->err != IMGK_OK || nbits <= 0)
        return;
    bw->bitbuf = (bw->bitbuf << nbits) | ((uint32_t)bits & ((1u << nbits) - 1u));
    bw->bitcnt += nbits;
    while (bw->bitcnt >= 8) {
        bw->bitcnt -= 8;
        uint8_t byte = (uint8_t)((bw->bitbuf >> bw->bitcnt) & 0xFFu);
        if (buf_put_u8(bw->out, byte) != IMGK_OK) {
            bw->err = IMGK_ERR_NOMEM;
            return;
        }
        if (byte == 0xFFu) {
            if (buf_put_u8(bw->out, 0x00u) != IMGK_OK) {
                bw->err = IMGK_ERR_NOMEM;
                return;
            }
        }
    }
}

static void jenc_flush_bits(JpegBitW* bw)
{
    if (bw->err != IMGK_OK)
        return;
    if (bw->bitcnt > 0) {
        int pad = 8 - bw->bitcnt;
        jenc_put_bits(bw, (uint16_t)((1u << pad) - 1u), pad);
    }
}

static int jenc_bit_len(int v)
{
    int a = v < 0 ? -v : v;
    int n = 0;
    while (a > 0) {
        a >>= 1;
        n++;
    }
    return n;
}

static void jenc_fdct8x8(const float block[64], const float qt_inv[64], int out_zz[64])
{
    static const float c[8][8] = {
        { 0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f,  0.35355339f },
        { 0.49039264f,  0.41573481f,  0.27778512f,  0.09754516f, -0.09754516f, -0.27778512f, -0.41573481f, -0.49039264f },
        { 0.46193977f,  0.19134172f, -0.19134172f, -0.46193977f, -0.46193977f, -0.19134172f,  0.19134172f,  0.46193977f },
        { 0.41573481f, -0.09754516f, -0.49039264f, -0.27778512f,  0.27778512f,  0.49039264f,  0.09754516f, -0.41573481f },
        { 0.35355339f, -0.35355339f, -0.35355339f,  0.35355339f,  0.35355339f, -0.35355339f, -0.35355339f,  0.35355339f },
        { 0.27778512f, -0.49039264f,  0.09754516f,  0.41573481f, -0.41573481f, -0.09754516f,  0.49039264f, -0.27778512f },
        { 0.19134172f, -0.46193977f,  0.46193977f, -0.19134172f, -0.19134172f,  0.46193977f, -0.46193977f,  0.19134172f },
        { 0.09754516f, -0.27778512f,  0.41573481f, -0.49039264f,  0.49039264f, -0.41573481f,  0.27778512f, -0.09754516f }
    };
    float tmp[64];
    for (int y = 0; y < 8; y++) {
        const float* r = block + y * 8;
        for (int u = 0; u < 8; u++) {
            float s = 0.0f;
            for (int x = 0; x < 8; x++)
                s += r[x] * c[u][x];
            tmp[y * 8 + u] = s;
        }
    }
    for (int i = 0; i < 64; i++) {
        int pos = jpeg_zz[i];
        int v = pos / 8;
        int u = pos % 8;
        float s = 0.0f;
        for (int y = 0; y < 8; y++)
            s += tmp[y * 8 + u] * c[v][y];
        float qv = s * qt_inv[pos];
        out_zz[i] = (int)(qv >= 0.0f ? (qv + 0.5f) : (qv - 0.5f));
    }
}

static void jenc_encode_du(JpegBitW* bw, const float block[64], const float qt_inv[64],
                           int* prev_dc, const JpegEncHuff* dc_h, const JpegEncHuff* ac_h)
{
    int zz[64];
    jenc_fdct8x8(block, qt_inv, zz);
    int diff = zz[0] - *prev_dc;
    *prev_dc = zz[0];
    if (diff == 0) {
        jenc_put_bits(bw, dc_h->code[0], dc_h->len[0]);
    } else {
        int s = jenc_bit_len(diff);
        uint16_t bits = diff < 0 ? (uint16_t)(diff - 1) : (uint16_t)diff;
        jenc_put_bits(bw, dc_h->code[s], dc_h->len[s]);
        jenc_put_bits(bw, bits, s);
    }

    int last = 63;
    while (last > 0 && zz[last] == 0)
        last--;
    int run = 0;
    for (int i = 1; i <= last; i++) {
        int val = zz[i];
        if (val == 0) {
            run++;
            if (run == 16) {
                jenc_put_bits(bw, ac_h->code[0xF0], ac_h->len[0xF0]);
                run = 0;
            }
            continue;
        }
        int s = jenc_bit_len(val);
        uint8_t sym = (uint8_t)((run << 4) | s);
        uint16_t bits = val < 0 ? (uint16_t)(val - 1) : (uint16_t)val;
        jenc_put_bits(bw, ac_h->code[sym], ac_h->len[sym]);
        jenc_put_bits(bw, bits, s);
        run = 0;
    }
    if (last < 63)
        jenc_put_bits(bw, ac_h->code[0x00], ac_h->len[0x00]);
}

static int jenc_write_dht(ImgkBuf* out, uint8_t tc_th, const uint8_t nrcodes[16],
                          const uint8_t* vals, size_t nvals)
{
    uint8_t hdr[4];
    hdr[0] = 0xFF;
    hdr[1] = 0xC4;
    imgk_wr_u16be(hdr + 2, (uint16_t)(2u + 1u + 16u + nvals));
    int rc = buf_append(out, hdr, 4);
    if (rc == IMGK_OK) rc = buf_put_u8(out, tc_th);
    if (rc == IMGK_OK) rc = buf_append(out, nrcodes, 16);
    if (rc == IMGK_OK) rc = buf_append(out, vals, nvals);
    return rc;
}

static int jpeg_encode_img(const imgk_img_t* img, const imgk_encode_opts_t* opts,
                           uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    int q = opts && opts->quality > 0 ? opts->quality : 80;
    if (q < 1) q = 1;
    if (q > 100) q = 100;
    int scale = (q < 50) ? (5000 / q) : (200 - 2 * q);

    uint8_t lqt[64], cqt[64];
    float lqt_inv[64], cqt_inv[64];
    for (int i = 0; i < 64; i++) {
        int lv = ((int)std_luma_qt[i] * scale + 50) / 100;
        int cv = ((int)std_chroma_qt[i] * scale + 50) / 100;
        if (lv < 1) lv = 1;
        if (lv > 255) lv = 255;
        if (cv < 1) cv = 1;
        if (cv > 255) cv = 255;
        lqt[i] = (uint8_t)lv;
        cqt[i] = (uint8_t)cv;
        lqt_inv[i] = 1.0f / (float)lv;
        cqt_inv[i] = 1.0f / (float)cv;
    }

    int gray = (img->channels <= 2);
    int ncomp = gray ? 1 : 3;
    int sub420 = (!gray && opts && opts->subsampling_420) ? 1 : 0;

    ImgkBuf out = { 0 };
    rc = buf_put_u16be(&out, 0xFFD8u);
    if (rc == IMGK_OK) {
        static const uint8_t jfif[18] = {
            0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 1, 1, 0, 0, 1, 0, 1, 0, 0
        };
        rc = buf_append(&out, jfif, sizeof(jfif));
    }
    if (rc == IMGK_OK && opts && !opts->strip_metadata && opts->exif && opts->exif_len > 0) {
        int has_hdr = (opts->exif_len >= 6 && memcmp(opts->exif, "Exif\0\0", 6) == 0);
        size_t pay = opts->exif_len + (has_hdr ? 0u : 6u);
        if (pay <= 65531u) {
            rc = buf_put_u16be(&out, 0xFFE1u);
            if (rc == IMGK_OK) rc = buf_put_u16be(&out, (uint16_t)(pay + 2u));
            if (rc == IMGK_OK && !has_hdr) rc = buf_append(&out, "Exif\0\0", 6);
            if (rc == IMGK_OK) rc = buf_append(&out, opts->exif, opts->exif_len);
        }
    }
    if (rc == IMGK_OK && opts && !opts->strip_metadata && opts->icc && opts->icc_len > 0) {
        const size_t chunk_max = 65500u;
        size_t total = (opts->icc_len + chunk_max - 1u) / chunk_max;
        if (total <= 255u) {
            for (size_t i = 0; i < total && rc == IMGK_OK; i++) {
                size_t off = i * chunk_max;
                size_t part = opts->icc_len - off;
                if (part > chunk_max) part = chunk_max;
                uint8_t hdr[18];
                hdr[0] = 0xFF; hdr[1] = 0xE2;
                imgk_wr_u16be(hdr + 2, (uint16_t)(2u + 14u + part));
                memcpy(hdr + 4, "ICC_PROFILE\0", 12);
                hdr[16] = (uint8_t)(i + 1u);
                hdr[17] = (uint8_t)total;
                rc = buf_append(&out, hdr, 18);
                if (rc == IMGK_OK) rc = buf_append(&out, opts->icc + off, part);
            }
        }
    }
    if (rc == IMGK_OK) {
        uint8_t dqt_hdr[5] = { 0xFF, 0xDB, 0x00, 67, 0 };
        uint8_t qzz[64];
        for (int i = 0; i < 64; i++) qzz[i] = lqt[jpeg_zz[i]];
        rc = buf_append(&out, dqt_hdr, 5);
        if (rc == IMGK_OK) rc = buf_append(&out, qzz, 64);
        if (rc == IMGK_OK && !gray) {
            dqt_hdr[4] = 1;
            for (int i = 0; i < 64; i++) qzz[i] = cqt[jpeg_zz[i]];
            rc = buf_append(&out, dqt_hdr, 5);
            if (rc == IMGK_OK) rc = buf_append(&out, qzz, 64);
        }
    }
    if (rc == IMGK_OK) {
        uint8_t sof[19];
        size_t slen = 8u + (size_t)ncomp * 3u;
        sof[0] = 0xFF; sof[1] = 0xC0;
        imgk_wr_u16be(sof + 2, (uint16_t)slen);
        sof[4] = 8;
        imgk_wr_u16be(sof + 5, (uint16_t)img->height);
        imgk_wr_u16be(sof + 7, (uint16_t)img->width);
        sof[9] = (uint8_t)ncomp;
        if (gray) {
            sof[10] = 1; sof[11] = 0x11; sof[12] = 0;
        } else {
            uint8_t samp0 = sub420 ? 0x22 : 0x11;
            sof[10] = 1; sof[11] = samp0; sof[12] = 0;
            sof[13] = 2; sof[14] = 0x11; sof[15] = 1;
            sof[16] = 3; sof[17] = 0x11; sof[18] = 1;
        }
        rc = buf_append(&out, sof, 2u + slen);
    }
    if (rc == IMGK_OK) rc = jenc_write_dht(&out, 0x00, std_dc_lum_nrcodes, std_dc_lum_vals, sizeof(std_dc_lum_vals));
    if (rc == IMGK_OK) rc = jenc_write_dht(&out, 0x10, std_ac_lum_nrcodes, std_ac_lum_vals, sizeof(std_ac_lum_vals));
    if (rc == IMGK_OK && !gray) {
        rc = jenc_write_dht(&out, 0x01, std_dc_chr_nrcodes, std_dc_chr_vals, sizeof(std_dc_chr_vals));
        if (rc == IMGK_OK) rc = jenc_write_dht(&out, 0x11, std_ac_chr_nrcodes, std_ac_chr_vals, sizeof(std_ac_chr_vals));
    }
    if (rc == IMGK_OK) {
        uint8_t sos[14];
        size_t slen = 6u + (size_t)ncomp * 2u;
        sos[0] = 0xFF; sos[1] = 0xDA;
        imgk_wr_u16be(sos + 2, (uint16_t)slen);
        sos[4] = (uint8_t)ncomp;
        if (gray) {
            sos[5] = 1; sos[6] = 0x00;
            sos[7] = 0; sos[8] = 63; sos[9] = 0;
        } else {
            sos[5] = 1; sos[6] = 0x00;
            sos[7] = 2; sos[8] = 0x11;
            sos[9] = 3; sos[10] = 0x11;
            sos[11] = 0; sos[12] = 63; sos[13] = 0;
        }
        rc = buf_append(&out, sos, 2u + slen);
    }
    if (rc != IMGK_OK) {
        free(out.data);
        return rc;
    }

    JpegEncHuff dc_lum, ac_lum, dc_chr, ac_chr;
    jenc_build_huff(std_dc_lum_nrcodes, std_dc_lum_vals, &dc_lum);
    jenc_build_huff(std_ac_lum_nrcodes, std_ac_lum_vals, &ac_lum);
    jenc_build_huff(std_dc_chr_nrcodes, std_dc_chr_vals, &dc_chr);
    jenc_build_huff(std_ac_chr_nrcodes, std_ac_chr_vals, &ac_chr);

    JpegBitW bw = { &out, 0u, 0, IMGK_OK };
    int dc_y = 0, dc_cb = 0, dc_cr = 0;
    uint32_t w = img->width, h = img->height, ch = img->channels;
    uint32_t mcu_step = sub420 ? 16u : 8u;

    for (uint32_t my = 0; my < h && bw.err == IMGK_OK; my += mcu_step) {
        for (uint32_t mx = 0; mx < w && bw.err == IMGK_OK; mx += mcu_step) {
            if (gray) {
                float by[64];
                for (uint32_t dy = 0; dy < 8u; dy++) {
                    uint32_t sy = (my + dy < h) ? (my + dy) : (h - 1u);
                    for (uint32_t dx = 0; dx < 8u; dx++) {
                        uint32_t sx = (mx + dx < w) ? (mx + dx) : (w - 1u);
                        by[dy * 8u + dx] = (float)img->data[((size_t)sy * w + sx) * ch] - 128.0f;
                    }
                }
                jenc_encode_du(&bw, by, lqt_inv, &dc_y, &dc_lum, &ac_lum);
            } else if (!sub420) {
                float by[64], bcb[64], bcr[64];
                for (uint32_t dy = 0; dy < 8u; dy++) {
                    uint32_t sy = (my + dy < h) ? (my + dy) : (h - 1u);
                    for (uint32_t dx = 0; dx < 8u; dx++) {
                        uint32_t sx = (mx + dx < w) ? (mx + dx) : (w - 1u);
                        const uint8_t* p = img->data + ((size_t)sy * w + sx) * ch;
                        float r = (float)p[0], g = (float)p[1], b = (float)p[2];
                        by[dy * 8u + dx] = (0.299f * r + 0.587f * g + 0.114f * b) - 128.0f;
                        bcb[dy * 8u + dx] = -0.168736f * r - 0.331264f * g + 0.5f * b;
                        bcr[dy * 8u + dx] = 0.5f * r - 0.418688f * g - 0.081312f * b;
                    }
                }
                jenc_encode_du(&bw, by, lqt_inv, &dc_y, &dc_lum, &ac_lum);
                jenc_encode_du(&bw, bcb, cqt_inv, &dc_cb, &dc_chr, &ac_chr);
                jenc_encode_du(&bw, bcr, cqt_inv, &dc_cr, &dc_chr, &ac_chr);
            } else {
                float by[4][64], bcb[64], bcr[64];
                for (uint32_t qy = 0; qy < 2u; qy++) {
                    for (uint32_t qx = 0; qx < 2u; qx++) {
                        uint32_t blk = qy * 2u + qx;
                        for (uint32_t dy = 0; dy < 8u; dy++) {
                            uint32_t sy = my + qy * 8u + dy;
                            if (sy >= h) sy = h - 1u;
                            for (uint32_t dx = 0; dx < 8u; dx++) {
                                uint32_t sx = mx + qx * 8u + dx;
                                if (sx >= w) sx = w - 1u;
                                const uint8_t* p = img->data + ((size_t)sy * w + sx) * ch;
                                by[blk][dy * 8u + dx] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) - 128.0f;
                            }
                        }
                    }
                }
                for (uint32_t dy = 0; dy < 8u; dy++) {
                    uint32_t sy0 = my + dy * 2u; if (sy0 >= h) sy0 = h - 1u;
                    uint32_t sy1 = my + dy * 2u + 1u; if (sy1 >= h) sy1 = h - 1u;
                    for (uint32_t dx = 0; dx < 8u; dx++) {
                        uint32_t sx0 = mx + dx * 2u; if (sx0 >= w) sx0 = w - 1u;
                        uint32_t sx1 = mx + dx * 2u + 1u; if (sx1 >= w) sx1 = w - 1u;
                        const uint8_t* p00 = img->data + ((size_t)sy0 * w + sx0) * ch;
                        const uint8_t* p01 = img->data + ((size_t)sy0 * w + sx1) * ch;
                        const uint8_t* p10 = img->data + ((size_t)sy1 * w + sx0) * ch;
                        const uint8_t* p11 = img->data + ((size_t)sy1 * w + sx1) * ch;
                        float r = 0.25f * ((float)p00[0] + p01[0] + p10[0] + p11[0]);
                        float g = 0.25f * ((float)p00[1] + p01[1] + p10[1] + p11[1]);
                        float b = 0.25f * ((float)p00[2] + p01[2] + p10[2] + p11[2]);
                        bcb[dy * 8u + dx] = -0.168736f * r - 0.331264f * g + 0.5f * b;
                        bcr[dy * 8u + dx] = 0.5f * r - 0.418688f * g - 0.081312f * b;
                    }
                }
                for (int blk = 0; blk < 4; blk++)
                    jenc_encode_du(&bw, by[blk], lqt_inv, &dc_y, &dc_lum, &ac_lum);
                jenc_encode_du(&bw, bcb, cqt_inv, &dc_cb, &dc_chr, &ac_chr);
                jenc_encode_du(&bw, bcr, cqt_inv, &dc_cr, &dc_chr, &ac_chr);
            }
        }
    }
    jenc_flush_bits(&bw);
    if (bw.err == IMGK_OK)
        bw.err = buf_put_u16be(&out, 0xFFD9u);
    if (bw.err != IMGK_OK) {
        free(out.data);
        return bw.err;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return IMGK_OK;
}

static uint32_t mask_shift_and_scale(uint32_t val, uint32_t mask)
{
    if (mask == 0)
        return 255u;
    int shift = 0;
    uint32_t m = mask;
    while ((m & 1u) == 0u) {
        m >>= 1u;
        shift++;
    }
    int bits = 0;
    uint32_t mm = m;
    while (mm > 0) {
        mm >>= 1u;
        bits++;
    }
    uint32_t v = (val & mask) >> shift;
    if (bits == 8) return v;
    if (bits == 0) return 0u;
    return (v * 255u) / ((1u << bits) - 1u);
}

static int bmp_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    if (len < 26 || buf[0] != 'B' || buf[1] != 'M')
        return IMGK_ERR_FORMAT;
    uint32_t dib_sz = imgk_rd_u32le(buf + 14);
    if (dib_sz < 12 || 14u + (size_t)dib_sz > len)
        return IMGK_ERR_FORMAT;
    int32_t w = 0, h = 0;
    uint16_t bpp = 0;
    if (dib_sz == 12) {
        w = (int32_t)imgk_rd_u16le(buf + 18);
        h = (int32_t)imgk_rd_u16le(buf + 20);
        bpp = imgk_rd_u16le(buf + 24);
    } else {
        if (dib_sz < 40) return IMGK_ERR_FORMAT;
        w = (int32_t)imgk_rd_u32le(buf + 18);
        h = (int32_t)imgk_rd_u32le(buf + 22);
        bpp = imgk_rd_u16le(buf + 28);
    }
    if (w <= 0 || h == 0 || h == INT32_MIN)
        return IMGK_ERR_FORMAT;
    uint32_t aw = (uint32_t)w;
    uint32_t ah = (uint32_t)(h < 0 ? -h : h);
    if (imgk_check_dims(aw, ah) != IMGK_OK)
        return IMGK_ERR_LIMIT;
    meta->format = IMGK_FMT_BMP;
    meta->width = aw;
    meta->height = ah;
    meta->channels = (bpp == 32) ? 4u : 3u;
    meta->has_alpha = (bpp == 32);
    meta->depth = 8;
    meta->pages = 1;
    meta->orientation = 1;
    meta->is_lossless = 1;
    meta->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static int bmp_decode_img(const uint8_t* buf, size_t len, imgk_img_t* img, imgk_meta_t* meta)
{
    imgk_meta_t m = { 0 };
    int rc = bmp_probe(buf, len, &m);
    if (rc != IMGK_OK)
        return rc;
    uint32_t off = imgk_rd_u32le(buf + 10);
    uint32_t dib_sz = imgk_rd_u32le(buf + 14);
    if (off >= len)
        return IMGK_ERR_FORMAT;
    int top_down = 0;
    uint16_t bpp = 0;
    uint32_t comp = 0, ncol = 0;
    uint32_t rmask = 0x00FF0000u, gmask = 0x0000FF00u, bmask = 0x000000FFu, amask = 0xFF000000u;
    size_t pal_off = 14u + dib_sz;
    if (dib_sz == 12) {
        bpp = imgk_rd_u16le(buf + 24);
        ncol = (bpp <= 8) ? (1u << bpp) : 0u;
    } else {
        int32_t sh = (int32_t)imgk_rd_u32le(buf + 22);
        top_down = (sh < 0);
        bpp = imgk_rd_u16le(buf + 28);
        comp = imgk_rd_u32le(buf + 30);
        ncol = imgk_rd_u32le(buf + 46);
        if (bpp <= 8 && ncol == 0)
            ncol = 1u << bpp;
        if (comp == 3u && dib_sz >= 52 && 14u + 52u <= len) {
            rmask = imgk_rd_u32le(buf + 54);
            gmask = imgk_rd_u32le(buf + 58);
            bmask = imgk_rd_u32le(buf + 62);
            amask = (dib_sz >= 56) ? imgk_rd_u32le(buf + 66) : 0u;
            if (dib_sz == 40) pal_off += 12u;
        }
    }
    if (comp != 0u && comp != 3u)
        return IMGK_ERR_UNSUPPORTED;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return IMGK_ERR_FORMAT;

    uint64_t row_bits = (uint64_t)m.width * bpp;
    uint64_t stride = ((row_bits + 31u) / 32u) * 4u;
    if (stride * m.height > len - off)
        return IMGK_ERR_FORMAT;

    uint8_t* px = NULL;
    rc = imgk_alloc_bytes((size_t)m.width * m.height * 4u, 1, 0, (void**)&px);
    if (rc != IMGK_OK)
        return rc;

    size_t pal_entry_sz = (dib_sz == 12) ? 3u : 4u;
    if (bpp == 8) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t idx = src[x];
                uint8_t r = 0, g = 0, b = 0;
                if (idx < ncol && pal_off + ((size_t)idx + 1u) * pal_entry_sz <= off) {
                    const uint8_t* pe = buf + pal_off + (size_t)idx * pal_entry_sz;
                    b = pe[0]; g = pe[1]; r = pe[2];
                }
                dst[(size_t)x * 4u] = r; dst[(size_t)x * 4u + 1u] = g;
                dst[(size_t)x * 4u + 2u] = b; dst[(size_t)x * 4u + 3u] = 255;
            }
        }
    } else if (bpp == 4) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t idx = (src[x / 2u] >> ((1u - (x & 1u)) * 4u)) & 0x0Fu;
                uint8_t r = 0, g = 0, b = 0;
                if (idx < ncol && pal_off + ((size_t)idx + 1u) * pal_entry_sz <= off) {
                    const uint8_t* pe = buf + pal_off + (size_t)idx * pal_entry_sz;
                    b = pe[0]; g = pe[1]; r = pe[2];
                }
                dst[(size_t)x * 4u] = r; dst[(size_t)x * 4u + 1u] = g;
                dst[(size_t)x * 4u + 2u] = b; dst[(size_t)x * 4u + 3u] = 255;
            }
        }
    } else if (bpp < 8) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t idx = (src[x / 8u] >> (7u - (x & 7u))) & 1u;
                uint8_t r = 0, g = 0, b = 0;
                if (idx < ncol && pal_off + ((size_t)idx + 1u) * pal_entry_sz <= off) {
                    const uint8_t* pe = buf + pal_off + (size_t)idx * pal_entry_sz;
                    b = pe[0]; g = pe[1]; r = pe[2];
                }
                dst[(size_t)x * 4u] = r; dst[(size_t)x * 4u + 1u] = g;
                dst[(size_t)x * 4u + 2u] = b; dst[(size_t)x * 4u + 3u] = 255;
            }
        }
    } else if (bpp == 16 && comp == 3u) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t v = imgk_rd_u16le(src + (size_t)x * 2u);
                dst[(size_t)x * 4u] = (uint8_t)mask_shift_and_scale(v, rmask);
                dst[(size_t)x * 4u + 1u] = (uint8_t)mask_shift_and_scale(v, gmask);
                dst[(size_t)x * 4u + 2u] = (uint8_t)mask_shift_and_scale(v, bmask);
                dst[(size_t)x * 4u + 3u] = amask ? (uint8_t)mask_shift_and_scale(v, amask) : 255;
            }
        }
    } else if (bpp == 16) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t v = imgk_rd_u16le(src + (size_t)x * 2u);
                dst[(size_t)x * 4u] = (uint8_t)(((v >> 10) & 31u) * 255u / 31u);
                dst[(size_t)x * 4u + 1u] = (uint8_t)(((v >> 5) & 31u) * 255u / 31u);
                dst[(size_t)x * 4u + 2u] = (uint8_t)((v & 31u) * 255u / 31u);
                dst[(size_t)x * 4u + 3u] = 255;
            }
        }
    } else if (bpp == 24) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                dst[(size_t)x * 4u] = src[(size_t)x * 3u + 2u];
                dst[(size_t)x * 4u + 1u] = src[(size_t)x * 3u + 1u];
                dst[(size_t)x * 4u + 2u] = src[(size_t)x * 3u];
                dst[(size_t)x * 4u + 3u] = 255;
            }
        }
    } else if (comp == 3u) {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t v = imgk_rd_u32le(src + (size_t)x * 4u);
                dst[(size_t)x * 4u] = (uint8_t)mask_shift_and_scale(v, rmask);
                dst[(size_t)x * 4u + 1u] = (uint8_t)mask_shift_and_scale(v, gmask);
                dst[(size_t)x * 4u + 2u] = (uint8_t)mask_shift_and_scale(v, bmask);
                dst[(size_t)x * 4u + 3u] = amask ? (uint8_t)mask_shift_and_scale(v, amask) : 255;
            }
        }
    } else {
        for (uint32_t y = 0; y < m.height; y++) {
            uint32_t sy = top_down ? y : (m.height - 1u - y);
            const uint8_t* src = buf + off + (size_t)sy * stride;
            uint8_t* dst = px + (size_t)y * m.width * 4u;
            for (uint32_t x = 0; x < m.width; x++) {
                uint32_t v = imgk_rd_u32le(src + (size_t)x * 4u);
                dst[(size_t)x * 4u] = (uint8_t)((v >> 16) & 0xFFu);
                dst[(size_t)x * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
                dst[(size_t)x * 4u + 2u] = (uint8_t)(v & 0xFFu);
                dst[(size_t)x * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
            }
        }
    }
    if (bpp == 32 && comp == 0u) {
        int any_nz = 0;
        for (size_t i = 3; i < (size_t)m.width * m.height * 4u; i += 4u) {
            if (px[i] != 0) {
                any_nz = 1;
                break;
            }
        }
        if (!any_nz) {
            for (size_t i = 3; i < (size_t)m.width * m.height * 4u; i += 4u)
                px[i] = 255;
        }
    }
    img->data = px;
    img->width = m.width;
    img->height = m.height;
    img->channels = 4;
    img->colorspace = IMGK_CS_SRGB;
    if (meta)
        *meta = m;
    return IMGK_OK;
}

static int bmp_encode_img(const imgk_img_t* img, uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    int has_a = (img->channels == 4 || img->channels == 2);
    uint32_t bpp = has_a ? 32u : 24u;
    uint32_t dib_sz = has_a ? 108u : 40u;
    uint32_t off = 14u + dib_sz;
    uint64_t stride64 = (((uint64_t)img->width * bpp + 31u) / 32u) * 4u;
    if (stride64 > SIZE_MAX / img->height)
        return IMGK_ERR_NOMEM;
    size_t pix_sz = (size_t)stride64 * img->height;
    if (pix_sz > UINT32_MAX - off)
        return IMGK_ERR_LIMIT;
    size_t total = off + pix_sz;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes(total, 1, 1, (void**)&out);
    if (rc != IMGK_OK)
        return rc;

    out[0] = 'B'; out[1] = 'M';
    imgk_wr_u32le(out + 2, (uint32_t)total);
    imgk_wr_u32le(out + 10, off);
    imgk_wr_u32le(out + 14, dib_sz);
    imgk_wr_u32le(out + 18, img->width);
    imgk_wr_u32le(out + 22, img->height);
    imgk_wr_u16le(out + 26, 1);
    imgk_wr_u16le(out + 28, (uint16_t)bpp);
    imgk_wr_u32le(out + 30, has_a ? 3u : 0u);
    imgk_wr_u32le(out + 34, (uint32_t)pix_sz);
    if (has_a) {
        imgk_wr_u32le(out + 54, 0x00FF0000u);
        imgk_wr_u32le(out + 58, 0x0000FF00u);
        imgk_wr_u32le(out + 62, 0x000000FFu);
        imgk_wr_u32le(out + 66, 0xFF000000u);
        imgk_wr_u32le(out + 70, 0x73524742u);
    }

    if (img->channels == 4) {
        for (uint32_t y = 0; y < img->height; y++) {
            uint32_t sy = img->height - 1u - y;
            const uint8_t* src = img->data + (size_t)sy * img->width * 4u;
            uint8_t* dst = out + off + (size_t)y * (size_t)stride64;
            for (uint32_t x = 0; x < img->width; x++) {
                dst[(size_t)x * 4u] = src[(size_t)x * 4u + 2u];
                dst[(size_t)x * 4u + 1u] = src[(size_t)x * 4u + 1u];
                dst[(size_t)x * 4u + 2u] = src[(size_t)x * 4u];
                dst[(size_t)x * 4u + 3u] = src[(size_t)x * 4u + 3u];
            }
        }
    } else if (img->channels == 3) {
        for (uint32_t y = 0; y < img->height; y++) {
            uint32_t sy = img->height - 1u - y;
            const uint8_t* src = img->data + (size_t)sy * img->width * 3u;
            uint8_t* dst = out + off + (size_t)y * (size_t)stride64;
            for (uint32_t x = 0; x < img->width; x++) {
                dst[(size_t)x * 3u] = src[(size_t)x * 3u + 2u];
                dst[(size_t)x * 3u + 1u] = src[(size_t)x * 3u + 1u];
                dst[(size_t)x * 3u + 2u] = src[(size_t)x * 3u];
            }
        }
    } else if (img->channels == 2) {
        for (uint32_t y = 0; y < img->height; y++) {
            uint32_t sy = img->height - 1u - y;
            const uint8_t* src = img->data + (size_t)sy * img->width * 2u;
            uint8_t* dst = out + off + (size_t)y * (size_t)stride64;
            for (uint32_t x = 0; x < img->width; x++) {
                uint8_t v = src[(size_t)x * 2u];
                dst[(size_t)x * 4u] = v;
                dst[(size_t)x * 4u + 1u] = v;
                dst[(size_t)x * 4u + 2u] = v;
                dst[(size_t)x * 4u + 3u] = src[(size_t)x * 2u + 1u];
            }
        }
    } else {
        for (uint32_t y = 0; y < img->height; y++) {
            uint32_t sy = img->height - 1u - y;
            const uint8_t* src = img->data + (size_t)sy * img->width;
            uint8_t* dst = out + off + (size_t)y * (size_t)stride64;
            for (uint32_t x = 0; x < img->width; x++) {
                uint8_t v = src[x];
                dst[(size_t)x * 3u] = v;
                dst[(size_t)x * 3u + 1u] = v;
                dst[(size_t)x * 3u + 2u] = v;
            }
        }
    }
    *out_buf = out;
    *out_len = total;
    return IMGK_OK;
}

static int gif_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    if (len < 13 || (memcmp(buf, "GIF87a", 6) != 0 && memcmp(buf, "GIF89a", 6) != 0))
        return IMGK_ERR_FORMAT;
    uint32_t w = imgk_rd_u16le(buf + 6);
    uint32_t h = imgk_rd_u16le(buf + 8);
    if (imgk_check_dims(w, h) != IMGK_OK)
        return IMGK_ERR_LIMIT;
    meta->format = IMGK_FMT_GIF;
    meta->width = w;
    meta->height = h;
    meta->channels = 4;
    meta->has_alpha = 1;
    meta->depth = 8;
    meta->pages = 1;
    meta->orientation = 1;
    meta->is_lossless = 0;
    meta->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static int gif_lzw_decode(const uint8_t* stream, size_t slen, int min_csz,
                          uint8_t* out, size_t out_cap, size_t* out_written)
{
    if (min_csz < 2 || min_csz > 8)
        return IMGK_ERR_FORMAT;
    uint32_t clear_code = 1u << min_csz;
    uint32_t eoi_code = clear_code + 1u;
    uint32_t prefix[4096];
    uint8_t suffix[4096];
    uint8_t stack[4096];
    memset(prefix, 0, sizeof(prefix));
    memset(suffix, 0, sizeof(suffix));
    for (uint32_t i = 0; i < clear_code; i++)
        suffix[i] = (uint8_t)i;

    uint32_t next_code = eoi_code + 1u;
    int code_size = min_csz + 1;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    size_t spos = 0, wpos = 0;
    uint32_t old_code = UINT32_MAX;
    uint8_t first_char = 0;

    for (;;) {
        while (bitcnt < code_size) {
            if (spos >= slen)
                break;
            bitbuf |= (uint32_t)stream[spos++] << bitcnt;
            bitcnt += 8;
        }
        if (bitcnt < code_size)
            break;
        uint32_t code = bitbuf & ((1u << code_size) - 1u);
        bitbuf >>= code_size;
        bitcnt -= code_size;

        if (code == clear_code) {
            next_code = eoi_code + 1u;
            code_size = min_csz + 1;
            old_code = UINT32_MAX;
            continue;
        }
        if (code == eoi_code)
            break;

        uint32_t in_code = code;
        size_t sp = 0;
        if (code >= next_code) {
            if (old_code == UINT32_MAX || code > next_code)
                return IMGK_ERR_FORMAT;
            stack[sp++] = first_char;
            code = old_code;
        }
        while (code >= clear_code && sp < 4096u) {
            if (code >= 4096u)
                return IMGK_ERR_FORMAT;
            stack[sp++] = suffix[code];
            code = prefix[code];
        }
        if (sp >= 4096u || code >= 4096u)
            return IMGK_ERR_FORMAT;
        first_char = suffix[code];
        stack[sp++] = first_char;
        while (sp > 0) {
            if (wpos >= out_cap)
                return IMGK_ERR_FORMAT;
            out[wpos++] = stack[--sp];
        }
        if (old_code != UINT32_MAX && next_code < 4096u) {
            prefix[next_code] = old_code;
            suffix[next_code] = first_char;
            next_code++;
            if (next_code == (1u << code_size) && code_size < 12)
                code_size++;
        }
        old_code = in_code;
    }
    *out_written = wpos;
    return IMGK_OK;
}

static int gif_decode_img(const uint8_t* buf, size_t len, imgk_img_t* img, imgk_meta_t* meta)
{
    imgk_meta_t m = { 0 };
    int rc = gif_probe(buf, len, &m);
    if (rc != IMGK_OK)
        return rc;
    uint8_t packed = buf[10];
    size_t pos = 13u;
    const uint8_t* gct = NULL;
    size_t gct_cnt = 0;
    if (packed & 0x80u) {
        gct_cnt = (size_t)1u << ((packed & 0x07u) + 1u);
        if (pos + gct_cnt * 3u > len)
            return IMGK_ERR_FORMAT;
        gct = buf + pos;
        pos += gct_cnt * 3u;
    }

    int trans_idx = -1;
    while (pos < len) {
        uint8_t blk = buf[pos++];
        if (blk == 0x3Bu)
            break;
        if (blk == 0x21u) {
            if (pos >= len) return IMGK_ERR_FORMAT;
            uint8_t label = buf[pos++];
            if (label == 0xF9u && pos + 5u <= len && buf[pos] >= 4u) {
                uint8_t gce_flags = buf[pos + 1u];
                if (gce_flags & 0x01u)
                    trans_idx = buf[pos + 4u];
            }
            while (pos < len) {
                uint8_t sub = buf[pos++];
                if (sub == 0) break;
                if (sub > len - pos) return IMGK_ERR_FORMAT;
                pos += sub;
            }
            continue;
        }
        if (blk == 0x2Cu) {
            if (pos + 9u > len) return IMGK_ERR_FORMAT;
            uint32_t iw = imgk_rd_u16le(buf + pos + 4u);
            uint32_t ih = imgk_rd_u16le(buf + pos + 6u);
            uint8_t ipack = buf[pos + 8u];
            pos += 9u;
            const uint8_t* ct = gct;
            size_t ct_cnt = gct_cnt;
            if (ipack & 0x80u) {
                ct_cnt = (size_t)1u << ((ipack & 0x07u) + 1u);
                if (pos + ct_cnt * 3u > len) return IMGK_ERR_FORMAT;
                ct = buf + pos;
                pos += ct_cnt * 3u;
            }
            if (!ct || iw == 0 || ih == 0 || iw > m.width || ih > m.height)
                return IMGK_ERR_FORMAT;
            if (pos >= len) return IMGK_ERR_FORMAT;
            int min_csz = buf[pos++];
            ImgkBuf lzw = { 0 };
            while (pos < len) {
                uint8_t sub = buf[pos++];
                if (sub == 0) break;
                if (sub > len - pos) {
                    free(lzw.data);
                    return IMGK_ERR_FORMAT;
                }
                if (buf_append(&lzw, buf + pos, sub) != IMGK_OK) {
                    free(lzw.data);
                    return IMGK_ERR_NOMEM;
                }
                pos += sub;
            }
            size_t npix = (size_t)iw * ih;
            uint8_t* indices = NULL;
            rc = imgk_alloc_bytes(npix, 1, 1, (void**)&indices);
            if (rc != IMGK_OK) {
                free(lzw.data);
                return rc;
            }
            size_t got = 0;
            rc = gif_lzw_decode(lzw.data, lzw.len, min_csz, indices, npix, &got);
            free(lzw.data);
            if (rc != IMGK_OK) {
                free(indices);
                return rc;
            }
            uint8_t* px = NULL;
            rc = imgk_alloc_bytes((size_t)m.width * m.height * 4u, 1, 1, (void**)&px);
            if (rc != IMGK_OK) {
                free(indices);
                return rc;
            }
            int interlaced = (ipack & 0x40u) != 0;
            static const uint32_t pass_start[4] = { 0, 4, 2, 1 };
            static const uint32_t pass_step[4] = { 8, 8, 4, 2 };
            uint32_t src_row = 0;
            if (interlaced) {
                for (int p = 0; p < 4; p++) {
                    for (uint32_t y = pass_start[p]; y < ih && src_row < ih; y += pass_step[p], src_row++) {
                        for (uint32_t x = 0; x < iw; x++) {
                            uint8_t idx = indices[(size_t)src_row * iw + x];
                            uint8_t* dst = px + ((size_t)y * m.width + x) * 4u;
                            if ((int)idx == trans_idx || idx >= ct_cnt) {
                                dst[3] = 0;
                            } else {
                                dst[0] = ct[(size_t)idx * 3u];
                                dst[1] = ct[(size_t)idx * 3u + 1u];
                                dst[2] = ct[(size_t)idx * 3u + 2u];
                                dst[3] = 255;
                            }
                        }
                    }
                }
            } else {
                for (uint32_t y = 0; y < ih; y++) {
                    for (uint32_t x = 0; x < iw; x++) {
                        uint8_t idx = indices[(size_t)y * iw + x];
                        uint8_t* dst = px + ((size_t)y * m.width + x) * 4u;
                        if ((int)idx == trans_idx || idx >= ct_cnt) {
                            dst[3] = 0;
                        } else {
                            dst[0] = ct[(size_t)idx * 3u];
                            dst[1] = ct[(size_t)idx * 3u + 1u];
                            dst[2] = ct[(size_t)idx * 3u + 2u];
                            dst[3] = 255;
                        }
                    }
                }
            }
            free(indices);
            img->data = px;
            img->width = m.width;
            img->height = m.height;
            img->channels = 4;
            img->colorspace = IMGK_CS_SRGB;
            if (meta)
                *meta = m;
            return IMGK_OK;
        }
        return IMGK_ERR_FORMAT;
    }
    return IMGK_ERR_FORMAT;
}

typedef struct {
    uint8_t r, g, b;
} GifRgb;

static int gif_quant_cmp_r(const void* a, const void* b) { return ((const GifRgb*)a)->r - ((const GifRgb*)b)->r; }
static int gif_quant_cmp_g(const void* a, const void* b) { return ((const GifRgb*)a)->g - ((const GifRgb*)b)->g; }
static int gif_quant_cmp_b(const void* a, const void* b) { return ((const GifRgb*)a)->b - ((const GifRgb*)b)->b; }

typedef struct {
    size_t off;
    size_t cnt;
} GifBox;

static int gif_encode_img(const imgk_img_t* img, uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    size_t npix = (size_t)img->width * img->height;
    int has_trans = 0;
    if (img->channels == 4 || img->channels == 2) {
        for (size_t i = 0; i < npix; i++) {
            uint8_t a = img->data[i * img->channels + (img->channels - 1u)];
            if (a < 128u) {
                has_trans = 1;
                break;
            }
        }
    }
    size_t step = npix > 65536u ? npix / 65536u : 1u;
    size_t max_samp = (npix + step - 1u) / step;
    GifRgb* samp = NULL;
    rc = imgk_alloc_bytes(max_samp > 0 ? max_samp : 1u, sizeof(GifRgb), 0, (void**)&samp);
    if (rc != IMGK_OK)
        return rc;
    size_t nsamp = 0;
    for (size_t i = 0; i < npix; i += step) {
        const uint8_t* p = img->data + i * img->channels;
        if ((img->channels == 4 || img->channels == 2) && p[img->channels - 1u] < 128u)
            continue;
        samp[nsamp].r = p[0];
        samp[nsamp].g = img->channels >= 3 ? p[1] : p[0];
        samp[nsamp].b = img->channels >= 3 ? p[2] : p[0];
        nsamp++;
    }
    uint8_t pal[256 * 3];
    memset(pal, 0, sizeof(pal));
    size_t max_cols = has_trans ? 255u : 256u;
    if (nsamp == 0) {
        max_cols = 1;
    } else {
        GifBox boxes[256];
        size_t nbox = 1;
        boxes[0].off = 0;
        boxes[0].cnt = nsamp;
        while (nbox < max_cols) {
            int best = -1;
            int best_range = 0;
            int best_ch = 0;
            for (size_t b = 0; b < nbox; b++) {
                if (boxes[b].cnt < 2u) continue;
                uint8_t rmin = 255, rmax = 0, gmin = 255, gmax = 0, bmin = 255, bmax = 0;
                for (size_t k = 0; k < boxes[b].cnt; k++) {
                    GifRgb c = samp[boxes[b].off + k];
                    if (c.r < rmin) rmin = c.r;
                    if (c.r > rmax) rmax = c.r;
                    if (c.g < gmin) gmin = c.g;
                    if (c.g > gmax) gmax = c.g;
                    if (c.b < bmin) bmin = c.b;
                    if (c.b > bmax) bmax = c.b;
                }
                int rr = rmax - rmin, gr = gmax - gmin, br = bmax - bmin;
                int mr = rr >= gr ? (rr >= br ? rr : br) : (gr >= br ? gr : br);
                int ch = rr >= gr ? (rr >= br ? 0 : 2) : (gr >= br ? 1 : 2);
                if (mr > best_range) {
                    best_range = mr;
                    best = (int)b;
                    best_ch = ch;
                }
            }
            if (best < 0 || best_range == 0)
                break;
            GifBox cur = boxes[best];
            qsort(samp + cur.off, cur.cnt, sizeof(GifRgb),
                  best_ch == 0 ? gif_quant_cmp_r : (best_ch == 1 ? gif_quant_cmp_g : gif_quant_cmp_b));
            size_t half = cur.cnt / 2u;
            boxes[best].cnt = half;
            boxes[nbox].off = cur.off + half;
            boxes[nbox].cnt = cur.cnt - half;
            nbox++;
        }
        for (size_t b = 0; b < nbox; b++) {
            uint64_t sr = 0, sg = 0, sb = 0;
            for (size_t k = 0; k < boxes[b].cnt; k++) {
                sr += samp[boxes[b].off + k].r;
                sg += samp[boxes[b].off + k].g;
                sb += samp[boxes[b].off + k].b;
            }
            pal[b * 3u] = (uint8_t)(sr / boxes[b].cnt);
            pal[b * 3u + 1u] = (uint8_t)(sg / boxes[b].cnt);
            pal[b * 3u + 2u] = (uint8_t)(sb / boxes[b].cnt);
        }
        max_cols = nbox;
    }
    free(samp);

    uint8_t* idx_buf = NULL;
    rc = imgk_alloc_bytes(npix, 1, 0, (void**)&idx_buf);
    if (rc != IMGK_OK)
        return rc;
    uint8_t trans_slot = has_trans ? (uint8_t)max_cols : 0u;
    for (size_t i = 0; i < npix; i++) {
        const uint8_t* p = img->data + i * img->channels;
        if (has_trans && p[img->channels - 1u] < 128u) {
            idx_buf[i] = trans_slot;
            continue;
        }
        uint8_t r = p[0];
        uint8_t g = img->channels >= 3 ? p[1] : p[0];
        uint8_t b = img->channels >= 3 ? p[2] : p[0];
        int best_d = INT_MAX;
        size_t best_i = 0;
        for (size_t c = 0; c < max_cols; c++) {
            int dr = (int)r - (int)pal[c * 3u];
            int dg = (int)g - (int)pal[c * 3u + 1u];
            int db = (int)b - (int)pal[c * 3u + 2u];
            int d = dr * dr + dg * dg + db * db;
            if (d < best_d) {
                best_d = d;
                best_i = c;
                if (d == 0) break;
            }
        }
        idx_buf[i] = (uint8_t)best_i;
    }

    ImgkBuf out = { 0 };
    uint8_t hdr[13];
    memcpy(hdr, "GIF89a", 6);
    imgk_wr_u16le(hdr + 6, (uint16_t)img->width);
    imgk_wr_u16le(hdr + 8, (uint16_t)img->height);
    hdr[10] = 0xF7u;
    hdr[11] = 0u;
    hdr[12] = 0u;
    rc = buf_append(&out, hdr, 13);
    if (rc == IMGK_OK) rc = buf_append(&out, pal, sizeof(pal));
    if (rc == IMGK_OK && has_trans) {
        uint8_t gce[8] = { 0x21, 0xF9, 0x04, 0x01, 0, 0, trans_slot, 0 };
        rc = buf_append(&out, gce, sizeof(gce));
    }
    if (rc == IMGK_OK) {
        uint8_t idesc[11] = { 0x2C, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8 };
        imgk_wr_u16le(idesc + 5, (uint16_t)img->width);
        imgk_wr_u16le(idesc + 7, (uint16_t)img->height);
        rc = buf_append(&out, idesc, sizeof(idesc));
    }
    if (rc == IMGK_OK) {
        uint16_t* htab = (uint16_t*)malloc(8192u * sizeof(uint16_t));
        uint32_t* hkey = (uint32_t*)malloc(8192u * sizeof(uint32_t));
        if (!htab || !hkey) {
            free(htab); free(hkey); free(idx_buf); free(out.data);
            return IMGK_ERR_NOMEM;
        }
        uint8_t sub[255];
        size_t sub_len = 0;
        uint32_t bitbuf = 0;
        int bitcnt = 0;
        int csz = 9;
        uint32_t next_code = 258u;
        memset(htab, 0xFF, 8192u * sizeof(uint16_t));

        bitbuf |= (uint32_t)256u << bitcnt;
        bitcnt += csz;
        while (bitcnt >= 8) {
            sub[sub_len++] = (uint8_t)(bitbuf & 0xFFu);
            bitbuf >>= 8;
            bitcnt -= 8;
            if (sub_len == 255u) {
                if (buf_put_u8(&out, 255u) != IMGK_OK || buf_append(&out, sub, 255u) != IMGK_OK) rc = IMGK_ERR_NOMEM;
                sub_len = 0;
            }
        }
        uint32_t ent = idx_buf[0];
        for (size_t i = 1; i < npix && rc == IMGK_OK; i++) {
            uint8_t k = idx_buf[i];
            uint32_t key = (ent << 8) | k;
            uint32_t hi = (key * 2654435761u) & 8191u;
            int found = 0;
            while (htab[hi] != 0xFFFFu) {
                if (hkey[hi] == key) {
                    ent = htab[hi];
                    found = 1;
                    break;
                }
                hi = (hi + 1u) & 8191u;
            }
            if (!found) {
                bitbuf |= (ent & ((1u << csz) - 1u)) << bitcnt;
                bitcnt += csz;
                while (bitcnt >= 8 && rc == IMGK_OK) {
                    sub[sub_len++] = (uint8_t)(bitbuf & 0xFFu);
                    bitbuf >>= 8; bitcnt -= 8;
                    if (sub_len == 255u) {
                        if (buf_put_u8(&out, 255u) != IMGK_OK || buf_append(&out, sub, 255u) != IMGK_OK) rc = IMGK_ERR_NOMEM;
                        sub_len = 0;
                    }
                }
                if (next_code < 4096u) {
                    hkey[hi] = key;
                    htab[hi] = (uint16_t)next_code;
                    if (next_code == (1u << csz) && csz < 12)
                        csz++;
                    next_code++;
                } else {
                    bitbuf |= (256u & ((1u << csz) - 1u)) << bitcnt;
                    bitcnt += csz;
                    memset(htab, 0xFF, 8192u * sizeof(uint16_t));
                    next_code = 258u;
                    csz = 9;
                }
                ent = k;
            }
        }
        bitbuf |= (ent & ((1u << csz) - 1u)) << bitcnt;
        bitcnt += csz;
        bitbuf |= (257u & ((1u << csz) - 1u)) << bitcnt;
        bitcnt += csz;
        while (bitcnt > 0 && rc == IMGK_OK) {
            sub[sub_len++] = (uint8_t)(bitbuf & 0xFFu);
            bitbuf >>= 8; bitcnt -= 8;
            if (sub_len == 255u) {
                if (buf_put_u8(&out, 255u) != IMGK_OK || buf_append(&out, sub, 255u) != IMGK_OK) rc = IMGK_ERR_NOMEM;
                sub_len = 0;
            }
        }
        if (sub_len > 0 && rc == IMGK_OK) {
            if (buf_put_u8(&out, (uint8_t)sub_len) != IMGK_OK || buf_append(&out, sub, sub_len) != IMGK_OK) rc = IMGK_ERR_NOMEM;
        }
        free(htab);
        free(hkey);
    }
    free(idx_buf);
    if (rc == IMGK_OK) rc = buf_put_u8(&out, 0u);
    if (rc == IMGK_OK) rc = buf_put_u8(&out, 0x3Bu);
    if (rc != IMGK_OK) {
        free(out.data);
        return rc;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return IMGK_OK;
}

int imgk_tiff_lzw_decode(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, size_t* out_len)
{
    uint32_t prefix[4096];
    uint8_t suffix[4096];
    uint8_t stack[4096];
    memset(prefix, 0, sizeof(prefix));
    memset(suffix, 0, sizeof(suffix));
    for (uint32_t i = 0; i < 256u; i++)
        suffix[i] = (uint8_t)i;

    uint32_t bitbuf = 0;
    int bitcnt = 0;
    size_t spos = 0, wpos = 0;
    int csz = 9;
    uint32_t next_code = 258u;
    uint32_t old_code = UINT32_MAX;
    uint8_t first_char = 0;

    for (;;) {
        while (bitcnt < csz) {
            if (spos >= src_len)
                break;
            bitbuf = (bitbuf << 8) | src[spos++];
            bitcnt += 8;
        }
        if (bitcnt < csz)
            break;
        bitcnt -= csz;
        uint32_t code = (bitbuf >> bitcnt) & ((1u << csz) - 1u);
        if (code == 256u) {
            csz = 9;
            next_code = 258u;
            old_code = UINT32_MAX;
            continue;
        }
        if (code == 257u)
            break;
        size_t sp = 0;
        uint32_t in_code = code;
        if (code >= next_code) {
            if (old_code == UINT32_MAX || code > next_code)
                return IMGK_ERR_FORMAT;
            stack[sp++] = first_char;
            code = old_code;
        }
        while (code >= 256u && sp < 4096u) {
            if (code >= 4096u)
                return IMGK_ERR_FORMAT;
            stack[sp++] = suffix[code];
            code = prefix[code];
        }
        if (sp >= 4096u || code >= 4096u)
            return IMGK_ERR_FORMAT;
        first_char = suffix[code];
        stack[sp++] = first_char;
        while (sp > 0) {
            if (wpos >= dst_cap)
                return IMGK_ERR_FORMAT;
            dst[wpos++] = stack[--sp];
        }
        if (old_code != UINT32_MAX && next_code < 4095u) {
            prefix[next_code] = old_code;
            suffix[next_code] = first_char;
            next_code++;
            if (next_code == 511u) csz = 10;
            else if (next_code == 1023u) csz = 11;
            else if (next_code == 2047u) csz = 12;
        }
        old_code = in_code;
    }
    *out_len = wpos;
    return IMGK_OK;
}

int imgk_tiff_lzw_encode(const uint8_t* src, size_t src_len, uint8_t** out_buf, size_t* out_len)
{
    ImgkBuf out = { 0 };
    if (src_len == 0) {
        *out_buf = NULL;
        *out_len = 0;
        return IMGK_OK;
    }
    uint16_t* htab = (uint16_t*)malloc(8192u * sizeof(uint16_t));
    uint32_t* hkey = (uint32_t*)malloc(8192u * sizeof(uint32_t));
    if (!htab || !hkey) {
        free(htab); free(hkey);
        return IMGK_ERR_NOMEM;
    }
    memset(htab, 0xFF, 8192u * sizeof(uint16_t));

    uint32_t bitbuf = 0;
    int bitcnt = 0;
    int csz = 9;
    uint32_t next_code = 258u;
    int rc = IMGK_OK;

    bitbuf = (bitbuf << csz) | 256u;
    bitcnt += csz;

    uint32_t ent = src[0];
    for (size_t i = 1; i < src_len && rc == IMGK_OK; i++) {
        uint8_t k = src[i];
        uint32_t key = (ent << 8) | k;
        uint32_t hi = (key * 2654435761u) & 8191u;
        int found = 0;
        while (htab[hi] != 0xFFFFu) {
            if (hkey[hi] == key) {
                ent = htab[hi];
                found = 1;
                break;
            }
            hi = (hi + 1u) & 8191u;
        }
        if (!found) {
            bitbuf = (bitbuf << csz) | ent;
            bitcnt += csz;
            while (bitcnt >= 8 && rc == IMGK_OK) {
                bitcnt -= 8;
                rc = buf_put_u8(&out, (uint8_t)((bitbuf >> bitcnt) & 0xFFu));
            }
            if (next_code < 4094u) {
                hkey[hi] = key;
                htab[hi] = (uint16_t)next_code;
                next_code++;
                if (next_code == 512u) csz = 10;
                else if (next_code == 1024u) csz = 11;
                else if (next_code == 2048u) csz = 12;
            } else {
                bitbuf = (bitbuf << csz) | 256u;
                bitcnt += csz;
                memset(htab, 0xFF, 8192u * sizeof(uint16_t));
                csz = 9;
                next_code = 258u;
            }
            ent = k;
        }
    }
    if (rc == IMGK_OK) {
        bitbuf = (bitbuf << csz) | ent;
        bitcnt += csz;
        while (bitcnt >= 8 && rc == IMGK_OK) {
            bitcnt -= 8;
            rc = buf_put_u8(&out, (uint8_t)((bitbuf >> bitcnt) & 0xFFu));
        }
        bitbuf = (bitbuf << csz) | 257u;
        bitcnt += csz;
        while (bitcnt >= 8 && rc == IMGK_OK) {
            bitcnt -= 8;
            rc = buf_put_u8(&out, (uint8_t)((bitbuf >> bitcnt) & 0xFFu));
        }
        if (bitcnt > 0 && rc == IMGK_OK)
            rc = buf_put_u8(&out, (uint8_t)((bitbuf << (8 - bitcnt)) & 0xFFu));
    }
    free(htab);
    free(hkey);
    if (rc != IMGK_OK) {
        free(out.data);
        return rc;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return IMGK_OK;
}

typedef struct {
    int be;
    uint32_t w, h;
    uint32_t bps, comp, photo, spp, rows_per_strip, planar, pred;
    uint32_t nstrips, ncounts;
    const uint8_t* strip_offs_ptr;
    uint16_t strip_offs_type;
    uint32_t strip_off_inline;
    const uint8_t* strip_cnt_ptr;
    uint16_t strip_cnt_type;
    uint32_t strip_cnt_inline;
} TiffIfd;

static uint32_t tiff_read_val_array(const uint8_t* p, uint16_t typ, int be)
{
    if (typ == 3u) return exif_u16(p, be);
    if (typ == 4u) return exif_u32(p, be);
    return 0;
}

static int tiff_parse_ifd(const uint8_t* buf, size_t len, TiffIfd* t, imgk_meta_t* meta)
{
    if (len < 8) return IMGK_ERR_FORMAT;
    int be = 0;
    if (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 42 && buf[3] == 0) be = 0;
    else if (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0 && buf[3] == 42) be = 1;
    else return IMGK_ERR_FORMAT;

    uint32_t ifd = exif_u32(buf + 4, be);
    if ((uint64_t)ifd + 2u > len) return IMGK_ERR_FORMAT;
    uint16_t nent = exif_u16(buf + ifd, be);
    if (nent > 256u) nent = 256u;

    memset(t, 0, sizeof(*t));
    t->be = be;
    t->bps = 8;
    t->comp = 1;
    t->photo = 2;
    t->spp = 1;
    t->planar = 1;
    t->pred = 1;

    meta->format = IMGK_FMT_TIFF;
    meta->depth = 8;
    meta->pages = 1;
    meta->orientation = 1;
    meta->is_lossless = 1;
    meta->colorspace = IMGK_CS_SRGB;

    size_t pos = (size_t)ifd + 2u;
    for (uint16_t i = 0; i < nent && pos + 12u <= len; i++, pos += 12u) {
        const uint8_t* e = buf + pos;
        uint16_t tag = exif_u16(e, be);
        uint16_t typ = exif_u16(e + 2, be);
        uint32_t cnt = exif_u32(e + 4, be);
        uint32_t voff = exif_u32(e + 8, be);
        uint32_t val = (typ == 3u && cnt == 1u) ? exif_u16(e + 8, be) : voff;
        size_t elem_sz = (typ == 3u) ? 2u : 4u;

        if (tag == 256u) t->w = val;
        else if (tag == 257u) t->h = val;
        else if (tag == 258u) {
            if (cnt == 1u) t->bps = val;
            else if (typ == 3u && (uint64_t)voff + 2u <= len) t->bps = exif_u16(buf + voff, be);
        } else if (tag == 259u) t->comp = val;
        else if (tag == 262u) t->photo = val;
        else if (tag == 274u && val >= 1u && val <= 8u) meta->orientation = val;
        else if (tag == 277u) t->spp = val;
        else if (tag == 278u) t->rows_per_strip = val;
        else if (tag == 284u) t->planar = val;
        else if (tag == 317u) t->pred = val;
        else if (tag == 273u) {
            t->nstrips = cnt;
            t->strip_offs_type = typ;
            if (cnt == 1u) t->strip_off_inline = (typ == 3u) ? exif_u16(e + 8, be) : voff;
            else if ((typ == 3u || typ == 4u) && (uint64_t)voff < len && (uint64_t)cnt * elem_sz <= len - voff)
                t->strip_offs_ptr = buf + voff;
        } else if (tag == 279u) {
            t->ncounts = cnt;
            t->strip_cnt_type = typ;
            if (cnt == 1u) t->strip_cnt_inline = (typ == 3u) ? exif_u16(e + 8, be) : voff;
            else if ((typ == 3u || typ == 4u) && (uint64_t)voff < len && (uint64_t)cnt * elem_sz <= len - voff)
                t->strip_cnt_ptr = buf + voff;
        } else if (tag == 282u && typ == 5u && cnt >= 1u && (uint64_t)voff + 8u <= len) {
            uint32_t num = exif_u32(buf + voff, be);
            uint32_t den = exif_u32(buf + voff + 4u, be);
            if (den > 0) meta->density = (double)num / (double)den;
        } else if (tag == 34675u && cnt > 0 && cnt <= IMGK_MAX_META_BYTES && (uint64_t)voff + cnt <= len && !meta->icc) {
            meta->icc = (uint8_t*)malloc(cnt);
            if (meta->icc) {
                memcpy(meta->icc, buf + voff, cnt);
                meta->icc_len = cnt;
            }
        }
    }
    if (t->rows_per_strip == 0)
        t->rows_per_strip = t->h;
    if (imgk_check_dims(t->w, t->h) != IMGK_OK)
        return IMGK_ERR_LIMIT;
    meta->width = t->w;
    meta->height = t->h;
    meta->depth = t->bps;
    meta->channels = t->spp;
    meta->has_alpha = (t->photo != 5 && t->spp >= 4) || (t->photo <= 1 && t->spp == 2);
    if (t->photo == 5 && t->spp == 4) meta->colorspace = IMGK_CS_CMYK;
    else if (t->photo <= 1 && t->spp <= 2) meta->colorspace = IMGK_CS_GRAYSCALE;
    else meta->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static int tiff_decode_img(const uint8_t* buf, size_t len, imgk_img_t* img, imgk_meta_t* meta)
{
    TiffIfd t;
    imgk_meta_t m = { 0 };
    int rc = tiff_parse_ifd(buf, len, &t, &m);
    if (rc != IMGK_OK)
        return rc;
    if (t.bps != 8 || (t.comp != 1 && t.comp != 5 && t.comp != 8 && t.comp != 32946)
        || (t.spp < 1 || t.spp > 4) || t.planar != 1 || t.nstrips == 0)
        return IMGK_ERR_UNSUPPORTED;

    uint32_t out_ch = 4u;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes((size_t)t.w * t.h * out_ch, 1, 1, (void**)&out);
    if (rc != IMGK_OK)
        return rc;

    size_t row_bytes = (size_t)t.w * t.spp;
    uint32_t row_cursor = 0;
    for (uint32_t s = 0; s < t.nstrips && row_cursor < t.h; s++) {
        uint32_t soff = (t.nstrips == 1u) ? t.strip_off_inline
            : (t.strip_offs_ptr ? tiff_read_val_array(t.strip_offs_ptr + (size_t)s * (t.strip_offs_type == 3u ? 2u : 4u), t.strip_offs_type, t.be) : 0u);
        uint32_t scnt = 0;
        if (t.ncounts == 1u && s == 0) scnt = t.strip_cnt_inline;
        else if (s < t.ncounts && t.strip_cnt_ptr)
            scnt = tiff_read_val_array(t.strip_cnt_ptr + (size_t)s * (t.strip_cnt_type == 3u ? 2u : 4u), t.strip_cnt_type, t.be);
        uint32_t rows_here = t.h - row_cursor;
        if (rows_here > t.rows_per_strip) rows_here = t.rows_per_strip;
        size_t need = (size_t)rows_here * row_bytes;
        if (scnt == 0) scnt = (uint32_t)need;
        if ((uint64_t)soff >= len || (uint64_t)scnt > len - soff) {
            free(out);
            return IMGK_ERR_FORMAT;
        }
        const uint8_t* raw_strip = NULL;
        uint8_t* owned_strip = NULL;
        if (t.comp == 1u) {
            if (scnt < need) { free(out); return IMGK_ERR_FORMAT; }
            raw_strip = buf + soff;
        } else if (t.comp == 8u || t.comp == 32946u) {
            dyn_outbuf_t ob = { 0 };
            ob.limit = (need > 0 && need <= SIZE_MAX / 2u) ? need * 2u : need;
            if (ob.limit < (size_t)IMGK_MAX_META_BYTES) ob.limit = IMGK_MAX_META_BYTES;
            if (dyn_zlib_inflate(buf + soff, scnt, &ob) != 0 || !ob.buf || ob.len < need) {
                free(ob.buf);
                free(out);
                return IMGK_ERR_FORMAT;
            }
            owned_strip = ob.buf;
            raw_strip = owned_strip;
        } else {
            rc = imgk_alloc_bytes(need, 1, 0, (void**)&owned_strip);
            if (rc != IMGK_OK) { free(out); return rc; }
            size_t got = 0;
            rc = imgk_tiff_lzw_decode(buf + soff, scnt, owned_strip, need, &got);
            if (rc != IMGK_OK || got < need) {
                free(owned_strip);
                free(out);
                return IMGK_ERR_FORMAT;
            }
            raw_strip = owned_strip;
        }
        if (t.pred == 2u) {
            if (!owned_strip) {
                if (imgk_alloc_bytes(need, 1, 0, (void**)&owned_strip) != IMGK_OK) { free(out); return IMGK_ERR_NOMEM; }
                memcpy(owned_strip, raw_strip, need);
                raw_strip = owned_strip;
            }
            for (uint32_t r = 0; r < rows_here; r++) {
                uint8_t* line = owned_strip + (size_t)r * row_bytes;
                for (size_t i = t.spp; i < row_bytes; i++)
                    line[i] = (uint8_t)(line[i] + line[i - t.spp]);
            }
        }
        if (m.colorspace == IMGK_CS_CMYK || t.spp >= 4u) {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    const uint8_t* p = src_row + (size_t)x * t.spp;
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = p[3];
                }
            }
        } else if (t.spp == 1u && t.photo == 0u) {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    uint8_t v = (uint8_t)(255u - src_row[x]);
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = v; o[1] = v; o[2] = v; o[3] = 255;
                }
            }
        } else if (t.spp == 1u) {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    uint8_t v = src_row[x];
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = v; o[1] = v; o[2] = v; o[3] = 255;
                }
            }
        } else if (t.spp == 2u && t.photo == 0u) {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    const uint8_t* p = src_row + (size_t)x * 2u;
                    uint8_t v = (uint8_t)(255u - p[0]);
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = v; o[1] = v; o[2] = v; o[3] = p[1];
                }
            }
        } else if (t.spp == 2u) {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    const uint8_t* p = src_row + (size_t)x * 2u;
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = p[0]; o[1] = p[0]; o[2] = p[0]; o[3] = p[1];
                }
            }
        } else {
            for (uint32_t r = 0; r < rows_here; r++) {
                const uint8_t* src_row = raw_strip + (size_t)r * row_bytes;
                uint8_t* dst_row = out + (size_t)(row_cursor + r) * t.w * 4u;
                for (uint32_t x = 0; x < t.w; x++) {
                    const uint8_t* p = src_row + (size_t)x * 3u;
                    uint8_t* o = dst_row + (size_t)x * 4u;
                    o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = 255;
                }
            }
        }
        free(owned_strip);
        row_cursor += rows_here;
    }
    img->data = out;
    img->width = t.w;
    img->height = t.h;
    img->channels = 4;
    img->colorspace = m.colorspace;
    if (meta)
        *meta = m;
    else
        imgk_meta_free(&m);
    return IMGK_OK;
}

static void tiff_write_tag(uint8_t* dst, uint16_t tag, uint16_t typ, uint32_t cnt, uint32_t val)
{
    imgk_wr_u16le(dst, tag);
    imgk_wr_u16le(dst + 2, typ);
    imgk_wr_u32le(dst + 4, cnt);
    if (typ == 3u && cnt == 1u) {
        imgk_wr_u16le(dst + 8, (uint16_t)val);
        imgk_wr_u16le(dst + 10, 0);
    } else {
        imgk_wr_u32le(dst + 8, val);
    }
}

static int tiff_encode_img(const imgk_img_t* img, const imgk_encode_opts_t* opts,
                           uint8_t** out_buf, size_t* out_len)
{
    int rc = imgk_check_dims(img->width, img->height);
    if (rc != IMGK_OK)
        return rc;
    uint32_t spp = img->channels;
    uint16_t photo = 2u;
    if (img->colorspace == IMGK_CS_CMYK && spp == 4u) photo = 5u;
    else if (spp <= 2u) photo = 1u;

    size_t pix_sz = (size_t)img->width * img->height * spp;
    int comp = 8;
    const uint8_t* payload = img->data;
    size_t pay_len = pix_sz;
    uint8_t* owned_pay = NULL;
    uint8_t* zbuf = NULL;
    size_t zlen = 0;
    if (opts && opts->compression_level == 0) {
        comp = 1;
    } else if (opts && opts->compression_level == -2) {
        comp = 5;
        rc = imgk_tiff_lzw_encode(img->data, pix_sz, &owned_pay, &pay_len);
        if (rc != IMGK_OK) return rc;
        payload = owned_pay;
    } else {
        int lvl = (opts && opts->compression_level >= 1 && opts->compression_level <= 9)
            ? opts->compression_level : 6;
        if (dyn_zlib_deflate(img->data, pix_sz, lvl, NULL, &zbuf, &zlen) == 0 && zbuf) {
            payload = zbuf;
            pay_len = zlen;
        } else {
            free(zbuf);
            zbuf = NULL;
            comp = 1;
        }
    }

    int has_icc = (opts && !opts->strip_metadata && opts->icc && opts->icc_len > 0);
    uint16_t ntags = (uint16_t)(9u + (spp > 1u ? 1u : 0u) + (has_icc ? 1u : 0u));
    uint32_t ifd_off = 8u;
    uint32_t extra_off = ifd_off + 2u + (uint32_t)ntags * 12u + 4u;
    uint32_t bps_off = extra_off;
    if (spp > 1u) extra_off += spp * 2u;
    uint32_t icc_off = extra_off;
    if (has_icc) extra_off += (uint32_t)opts->icc_len;
    uint32_t strip_off = extra_off;

    if ((size_t)strip_off > SIZE_MAX - pay_len) {
        free(owned_pay);
        free(zbuf);
        return IMGK_ERR_NOMEM;
    }
    size_t total = (size_t)strip_off + pay_len;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes(total, 1, 1, (void**)&out);
    if (rc != IMGK_OK) {
        free(owned_pay);
        free(zbuf);
        return rc;
    }
    out[0] = 'I'; out[1] = 'I';
    imgk_wr_u16le(out + 2, 42u);
    imgk_wr_u32le(out + 4, ifd_off);
    imgk_wr_u16le(out + ifd_off, ntags);

    uint8_t* ent = out + ifd_off + 2u;
    uint32_t ori = (opts && opts->orientation >= 1u && opts->orientation <= 8u) ? opts->orientation : 1u;
    tiff_write_tag(ent, 256u, 4u, 1u, img->width); ent += 12;
    tiff_write_tag(ent, 257u, 4u, 1u, img->height); ent += 12;
    if (spp == 1u) {
        tiff_write_tag(ent, 258u, 3u, 1u, 8u);
    } else {
        tiff_write_tag(ent, 258u, 3u, spp, bps_off);
        for (uint32_t i = 0; i < spp; i++)
            imgk_wr_u16le(out + bps_off + (size_t)i * 2u, 8u);
    }
    ent += 12;
    tiff_write_tag(ent, 259u, 3u, 1u, (uint32_t)comp); ent += 12;
    tiff_write_tag(ent, 262u, 3u, 1u, photo); ent += 12;
    tiff_write_tag(ent, 273u, 4u, 1u, strip_off); ent += 12;
    tiff_write_tag(ent, 274u, 3u, 1u, ori); ent += 12;
    tiff_write_tag(ent, 277u, 3u, 1u, spp); ent += 12;
    tiff_write_tag(ent, 278u, 4u, 1u, img->height); ent += 12;
    if (spp > 1u) {
        tiff_write_tag(ent, 279u, 4u, 1u, (uint32_t)pay_len);
        ent += 12;
    }
    if (has_icc) {
        tiff_write_tag(ent, 34675u, 7u, (uint32_t)opts->icc_len, icc_off);
        memcpy(out + icc_off, opts->icc, opts->icc_len);
    }
    memcpy(out + strip_off, payload, pay_len);
    free(owned_pay);
    free(zbuf);
    *out_buf = out;
    *out_len = total;
    return IMGK_OK;
}

static int avif_parse_boxes(const uint8_t* buf, size_t start, size_t end, int depth, imgk_meta_t* meta)
{
    if (depth > 8)
        return IMGK_OK;
    size_t pos = start;
    while (pos + 8u <= end) {
        uint64_t bsz = imgk_rd_u32be(buf + pos);
        const uint8_t* typ = buf + pos + 4u;
        size_t hdr = 8u;
        if (bsz == 1u) {
            if (pos + 16u > end) break;
            bsz = ((uint64_t)imgk_rd_u32be(buf + pos + 8u) << 32) | imgk_rd_u32be(buf + pos + 12u);
            hdr = 16u;
        } else if (bsz == 0u) {
            bsz = end - pos;
        }
        if (bsz < hdr || bsz > end - pos)
            break;
        size_t body = pos + hdr;
        size_t bend = pos + (size_t)bsz;

        if (memcmp(typ, "meta", 4) == 0 && body + 4u <= bend) {
            avif_parse_boxes(buf, body + 4u, bend, depth + 1, meta);
        } else if (memcmp(typ, "iprp", 4) == 0 || memcmp(typ, "ipco", 4) == 0) {
            avif_parse_boxes(buf, body, bend, depth + 1, meta);
        } else if (memcmp(typ, "ispe", 4) == 0 && body + 12u <= bend) {
            meta->width = imgk_rd_u32be(buf + body + 4u);
            meta->height = imgk_rd_u32be(buf + body + 8u);
        } else if (memcmp(typ, "pixi", 4) == 0 && body + 5u <= bend) {
            uint8_t nch = buf[body + 4u];
            if (nch >= 1 && nch <= 4)
                meta->channels = nch;
            if (body + 6u <= bend)
                meta->depth = buf[body + 5u];
        } else if (memcmp(typ, "colr", 4) == 0 && body + 4u <= bend) {
            if ((memcmp(buf + body, "prof", 4) == 0 || memcmp(buf + body, "rICC", 4) == 0)
                && !meta->icc && bend - (body + 4u) <= IMGK_MAX_META_BYTES) {
                size_t ilen = bend - (body + 4u);
                meta->icc = (uint8_t*)malloc(ilen);
                if (meta->icc) {
                    memcpy(meta->icc, buf + body + 4u, ilen);
                    meta->icc_len = ilen;
                }
            }
        } else if (memcmp(typ, "irot", 4) == 0 && body + 1u <= bend) {
            uint8_t ang = buf[body] & 3u;
            if (ang == 1u) meta->orientation = 8;
            else if (ang == 2u) meta->orientation = 3;
            else if (ang == 3u) meta->orientation = 6;
        }
        pos = bend;
    }
    return IMGK_OK;
}

static int avif_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta)
{
    if (imgk_detect(buf, len) != IMGK_FMT_AVIF)
        return IMGK_ERR_FORMAT;
    meta->format = IMGK_FMT_AVIF;
    meta->channels = 3;
    meta->depth = 8;
    meta->pages = 1;
    meta->orientation = 1;
    meta->colorspace = IMGK_CS_SRGB;
    avif_parse_boxes(buf, 0, len, 0, meta);
    if (meta->width == 0 || meta->height == 0)
        return IMGK_ERR_FORMAT;
    if (imgk_check_dims(meta->width, meta->height) != IMGK_OK)
        return IMGK_ERR_LIMIT;
    return IMGK_OK;
}

int imgk_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta_out)
{
    if (!buf || !meta_out || len < 4)
        return IMGK_ERR_INVAL;
    memset(meta_out, 0, sizeof(*meta_out));
    imgk_format_t fmt = imgk_detect(buf, len);
    int rc = IMGK_ERR_FORMAT;
    switch (fmt) {
    case IMGK_FMT_PNG:  rc = png_probe_chunks(buf, len, meta_out); break;
    case IMGK_FMT_JPEG: rc = jpeg_probe_markers(buf, len, meta_out); break;
    case IMGK_FMT_WEBP: rc = imgk_webp_probe(buf, len, meta_out); break;
    case IMGK_FMT_GIF:  rc = gif_probe(buf, len, meta_out); break;
    case IMGK_FMT_BMP:  rc = bmp_probe(buf, len, meta_out); break;
    case IMGK_FMT_TIFF: {
        TiffIfd t;
        rc = tiff_parse_ifd(buf, len, &t, meta_out);
        break;
    }
    case IMGK_FMT_AVIF: rc = avif_probe(buf, len, meta_out); break;
    case IMGK_FMT_RAW:
    case IMGK_FMT_UNKNOWN:
    default: rc = IMGK_ERR_FORMAT; break;
    }
    if (rc != IMGK_OK)
        imgk_meta_free(meta_out);
    return rc;
}

int imgk_decode(const uint8_t* buf, size_t len, imgk_img_t* img_out, imgk_meta_t* meta_out)
{
    if (!buf || !img_out || len < 4)
        return IMGK_ERR_INVAL;
    memset(img_out, 0, sizeof(*img_out));
    imgk_format_t fmt = imgk_detect(buf, len);
    if (fmt == IMGK_FMT_PNG) {
        imgk_meta_t m = { 0 };
        int rc = png_probe_chunks(buf, len, &m);
        if (rc != IMGK_OK) {
            imgk_meta_free(&m);
            return rc;
        }
        int w = 0, h = 0;
        unsigned char* raw = png_decode_rgba(buf, len, &w, &h);
        if (!raw || w <= 0 || h <= 0 || imgk_check_dims((uint32_t)w, (uint32_t)h) != IMGK_OK) {
            svg_mfree(raw);
            imgk_meta_free(&m);
            return IMGK_ERR_FORMAT;
        }
        size_t bytes = (size_t)w * (size_t)h * 4u;
        uint8_t* cp = NULL;
        rc = imgk_alloc_bytes(bytes, 1, 0, (void**)&cp);
        if (rc == IMGK_OK)
            memcpy(cp, raw, bytes);
        svg_mfree(raw);
        if (rc != IMGK_OK) {
            imgk_meta_free(&m);
            return rc;
        }
        img_out->data = cp;
        img_out->width = (uint32_t)w;
        img_out->height = (uint32_t)h;
        img_out->channels = 4;
        img_out->colorspace = IMGK_CS_SRGB;
        if (meta_out) *meta_out = m;
        else imgk_meta_free(&m);
        return IMGK_OK;
    }
    if (fmt == IMGK_FMT_JPEG) {
        imgk_meta_t m = { 0 };
        int rc = jpeg_probe_markers(buf, len, &m);
        if (rc != IMGK_OK) {
            imgk_meta_free(&m);
            return rc;
        }
        int w = 0, h = 0;
        unsigned char* raw = jpeg_decode_rgba(buf, len, &w, &h);
        if (!raw || w <= 0 || h <= 0 || imgk_check_dims((uint32_t)w, (uint32_t)h) != IMGK_OK) {
            svg_mfree(raw);
            imgk_meta_free(&m);
            return IMGK_ERR_FORMAT;
        }
        size_t bytes = (size_t)w * (size_t)h * 4u;
        uint8_t* cp = NULL;
        rc = imgk_alloc_bytes(bytes, 1, 0, (void**)&cp);
        if (rc == IMGK_OK)
            memcpy(cp, raw, bytes);
        svg_mfree(raw);
        if (rc != IMGK_OK) {
            imgk_meta_free(&m);
            return rc;
        }
        img_out->data = cp;
        img_out->width = (uint32_t)w;
        img_out->height = (uint32_t)h;
        img_out->channels = 4;
        img_out->colorspace = IMGK_CS_SRGB;
        if (meta_out) *meta_out = m;
        else imgk_meta_free(&m);
        return IMGK_OK;
    }
    if (fmt == IMGK_FMT_WEBP)
        return imgk_webp_decode(buf, len, img_out, meta_out);
    if (fmt == IMGK_FMT_GIF)
        return gif_decode_img(buf, len, img_out, meta_out);
    if (fmt == IMGK_FMT_BMP)
        return bmp_decode_img(buf, len, img_out, meta_out);
    if (fmt == IMGK_FMT_TIFF)
        return tiff_decode_img(buf, len, img_out, meta_out);
    if (fmt == IMGK_FMT_AVIF)
        return IMGK_ERR_UNSUPPORTED;
    return IMGK_ERR_FORMAT;
}

int imgk_encode(const imgk_img_t* img, imgk_format_t fmt, const imgk_encode_opts_t* opts,
                uint8_t** out_buf, size_t* out_len)
{
    if (!img || !img->data || !out_buf || !out_len)
        return IMGK_ERR_INVAL;
    *out_buf = NULL;
    *out_len = 0;
    imgk_img_t tmp = { 0 };
    const imgk_img_t* src = img;
    int need_free = 0;
    if (img->colorspace != IMGK_CS_SRGB && !(fmt == IMGK_FMT_TIFF && img->colorspace == IMGK_CS_CMYK)) {
        int rc = imgk_convert_colorspace(img, IMGK_CS_SRGB, &tmp);
        if (rc != IMGK_OK)
            return rc;
        src = &tmp;
        need_free = 1;
    }
    int rc = IMGK_ERR_UNSUPPORTED;
    switch (fmt) {
    case IMGK_FMT_PNG:  rc = png_encode_img(src, opts, out_buf, out_len); break;
    case IMGK_FMT_JPEG: rc = jpeg_encode_img(src, opts, out_buf, out_len); break;
    case IMGK_FMT_WEBP: rc = imgk_webp_encode(src, opts, out_buf, out_len); break;
    case IMGK_FMT_GIF:  rc = gif_encode_img(src, out_buf, out_len); break;
    case IMGK_FMT_BMP:  rc = bmp_encode_img(src, out_buf, out_len); break;
    case IMGK_FMT_TIFF: rc = tiff_encode_img(src, opts, out_buf, out_len); break;
    case IMGK_FMT_RAW: {
        size_t bytes = (size_t)src->width * src->height * src->channels;
        uint8_t* raw = NULL;
        rc = imgk_alloc_bytes(bytes, 1, 0, (void**)&raw);
        if (rc == IMGK_OK) {
            memcpy(raw, src->data, bytes);
            *out_buf = raw;
            *out_len = bytes;
        }
        break;
    }
    case IMGK_FMT_AVIF:
    case IMGK_FMT_UNKNOWN:
    default: rc = IMGK_ERR_UNSUPPORTED; break;
    }
    if (need_free)
        imgk_img_free(&tmp);
    return rc;
}

int imgk_strip_container_metadata(const uint8_t* buf, size_t len, uint8_t** out_buf, size_t* out_len)
{
    if (!buf || !out_buf || !out_len || len < 4)
        return IMGK_ERR_INVAL;
    imgk_format_t fmt = imgk_detect(buf, len);
    ImgkBuf out = { 0 };
    int rc = IMGK_OK;

    if (fmt == IMGK_FMT_PNG && len >= 8) {
        rc = buf_append(&out, buf, 8);
        size_t pos = 8;
        while (pos + 12u <= len && rc == IMGK_OK) {
            uint32_t clen = imgk_rd_u32be(buf + pos);
            const uint8_t* ct = buf + pos + 4u;
            if ((uint64_t)clen + 12u > len - pos) { rc = IMGK_ERR_FORMAT; break; }
            int keep = (memcmp(ct, "eXIf", 4) != 0 && memcmp(ct, "iCCP", 4) != 0
                && memcmp(ct, "tEXt", 4) != 0 && memcmp(ct, "zTXt", 4) != 0
                && memcmp(ct, "iTXt", 4) != 0 && memcmp(ct, "tIME", 4) != 0);
            if (keep)
                rc = buf_append(&out, buf + pos, 12u + (size_t)clen);
            pos += 12u + (size_t)clen;
            if (memcmp(ct, "IEND", 4) == 0)
                break;
        }
    } else if (fmt == IMGK_FMT_JPEG) {
        rc = buf_put_u16be(&out, 0xFFD8u);
        size_t pos = 2;
        while (pos + 2u <= len && rc == IMGK_OK) {
            if (buf[pos] != 0xFF) { rc = IMGK_ERR_FORMAT; break; }
            while (pos < len && buf[pos] == 0xFF) pos++;
            if (pos >= len) break;
            uint8_t m = buf[pos++];
            if (m == 0xD9u) {
                rc = buf_put_u16be(&out, 0xFFD9u);
                break;
            }
            if (m == 0xDAu) {
                uint8_t mk[2] = { 0xFF, m };
                rc = buf_append(&out, mk, 2);
                if (rc == IMGK_OK) rc = buf_append(&out, buf + pos, len - pos);
                break;
            }
            if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
                uint8_t mk[2] = { 0xFF, m };
                rc = buf_append(&out, mk, 2);
                continue;
            }
            if (pos + 2u > len) { rc = IMGK_ERR_FORMAT; break; }
            uint16_t seglen = imgk_rd_u16be(buf + pos);
            if (seglen < 2u || pos + seglen > len) { rc = IMGK_ERR_FORMAT; break; }
            int strip = ((m >= 0xE1 && m <= 0xEF) || m == 0xFE);
            if (!strip) {
                uint8_t mk[2] = { 0xFF, m };
                rc = buf_append(&out, mk, 2);
                if (rc == IMGK_OK) rc = buf_append(&out, buf + pos, seglen);
            }
            pos += seglen;
        }
    } else if (fmt == IMGK_FMT_WEBP && len >= 12) {
        rc = buf_append(&out, buf, 12);
        size_t pos = 12;
        while (pos + 8u <= len && rc == IMGK_OK) {
            const uint8_t* fc = buf + pos;
            uint32_t csz = imgk_rd_u32le(buf + pos + 4u);
            size_t padded = (size_t)csz + ((csz & 1u) ? 1u : 0u);
            if (8u + padded > len - pos) { rc = IMGK_ERR_FORMAT; break; }
            int strip = (memcmp(fc, "EXIF", 4) == 0 || memcmp(fc, "ICCP", 4) == 0 || memcmp(fc, "XMP ", 4) == 0);
            if (!strip) {
                if (memcmp(fc, "VP8X", 4) == 0 && csz >= 10u) {
                    uint8_t mod[18];
                    memcpy(mod, buf + pos, 18);
                    mod[8] &= (uint8_t)~0x2Cu;
                    rc = buf_append(&out, mod, 18);
                } else {
                    rc = buf_append(&out, buf + pos, 8u + padded);
                }
            }
            pos += 8u + padded;
        }
        if (rc == IMGK_OK && out.len >= 12)
            imgk_wr_u32le(out.data + 4, (uint32_t)(out.len - 8u));
    } else {
        imgk_img_t tmp = { 0 };
        imgk_encode_opts_t eopts = { 0 };
        eopts.strip_metadata = 1;
        eopts.quality = 90;
        rc = imgk_decode(buf, len, &tmp, NULL);
        if (rc == IMGK_OK) {
            rc = imgk_encode(&tmp, fmt, &eopts, out_buf, out_len);
            imgk_img_free(&tmp);
            return rc;
        }
        return rc;
    }
    if (rc != IMGK_OK) {
        free(out.data);
        return rc;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return IMGK_OK;
}
