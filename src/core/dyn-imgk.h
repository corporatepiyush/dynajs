#ifndef DYN_IMGK_H
#define DYN_IMGK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IMGK_MAX_DIM        32768u
#define IMGK_MAX_PIXELS     (64u * 1024u * 1024u)
#define IMGK_MAX_META_BYTES (16u * 1024u * 1024u)

typedef enum {
    IMGK_OK = 0,
    IMGK_ERR_INVAL = -1,
    IMGK_ERR_FORMAT = -2,
    IMGK_ERR_LIMIT = -3,
    IMGK_ERR_NOMEM = -4,
    IMGK_ERR_UNSUPPORTED = -5
} imgk_rc_t;

typedef enum {
    IMGK_FMT_UNKNOWN = 0,
    IMGK_FMT_PNG = 1,
    IMGK_FMT_JPEG = 2,
    IMGK_FMT_WEBP = 3,
    IMGK_FMT_GIF = 4,
    IMGK_FMT_BMP = 5,
    IMGK_FMT_TIFF = 6,
    IMGK_FMT_AVIF = 7,
    IMGK_FMT_RAW = 8
} imgk_format_t;

typedef enum {
    IMGK_CS_SRGB = 0,
    IMGK_CS_LINEAR_RGB = 1,
    IMGK_CS_GRAYSCALE = 2,
    IMGK_CS_CMYK = 3,
    IMGK_CS_CIELAB = 4,
    IMGK_CS_HSL = 5
} imgk_colorspace_t;

typedef enum {
    IMGK_FILTER_LANCZOS3 = 0,
    IMGK_FILTER_LANCZOS2 = 1,
    IMGK_FILTER_BICUBIC = 2,
    IMGK_FILTER_MITCHELL = 3,
    IMGK_FILTER_BILINEAR = 4,
    IMGK_FILTER_NEAREST = 5
} imgk_filter_t;

typedef enum {
    IMGK_FIT_COVER = 0,
    IMGK_FIT_CONTAIN = 1,
    IMGK_FIT_FILL = 2,
    IMGK_FIT_INSIDE = 3,
    IMGK_FIT_OUTSIDE = 4
} imgk_fit_t;

typedef enum {
    IMGK_BLEND_OVER = 0,
    IMGK_BLEND_IN = 1,
    IMGK_BLEND_OUT = 2,
    IMGK_BLEND_ATOP = 3,
    IMGK_BLEND_XOR = 4,
    IMGK_BLEND_DEST_OVER = 5,
    IMGK_BLEND_MULTIPLY = 6,
    IMGK_BLEND_SCREEN = 7,
    IMGK_BLEND_ADD = 8
} imgk_blend_t;

typedef struct {
    uint8_t* data;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
    imgk_colorspace_t colorspace;
} imgk_img_t;

typedef struct {
    imgk_format_t format;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
    uint32_t depth;
    uint32_t pages;
    uint32_t orientation;
    double density;
    int has_alpha;
    int is_lossless;
    imgk_colorspace_t colorspace;
    uint8_t* exif;
    size_t exif_len;
    uint8_t* icc;
    size_t icc_len;
    char make[64];
    char model[64];
    char software[64];
    char datetime[32];
} imgk_meta_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    imgk_fit_t fit;
    imgk_filter_t filter;
    uint8_t bg[4];
    double pos_x;
    double pos_y;
    int linear_light;
} imgk_resize_opts_t;

typedef struct {
    int quality;
    int compression_level;
    int lossless;
    int near_lossless;
    int effort;
    int strip_metadata;
    int subsampling_420;
    const uint8_t* exif;
    size_t exif_len;
    const uint8_t* icc;
    size_t icc_len;
    uint32_t orientation;
} imgk_encode_opts_t;

void imgk_img_free(imgk_img_t* img);
void imgk_meta_free(imgk_meta_t* meta);
void imgk_meta_copy(imgk_meta_t* dst, const imgk_meta_t* src);

const char* imgk_format_name(imgk_format_t fmt);
imgk_format_t imgk_format_from_name(const char* name);
const char* imgk_colorspace_name(imgk_colorspace_t cs);
imgk_colorspace_t imgk_colorspace_from_name(const char* name);

imgk_format_t imgk_detect(const uint8_t* buf, size_t len);
int imgk_probe(const uint8_t* buf, size_t len, imgk_meta_t* meta_out);
int imgk_decode(const uint8_t* buf, size_t len, imgk_img_t* img_out, imgk_meta_t* meta_out);
int imgk_encode(const imgk_img_t* img, imgk_format_t fmt, const imgk_encode_opts_t* opts,
                uint8_t** out_buf, size_t* out_len);

int imgk_parse_exif_ifd(const uint8_t* exif, size_t len, imgk_meta_t* meta);
int imgk_strip_container_metadata(const uint8_t* buf, size_t len, uint8_t** out_buf, size_t* out_len);

int imgk_resize(const imgk_img_t* src, const imgk_resize_opts_t* opts, imgk_img_t* dst);
int imgk_crop(const imgk_img_t* src, uint32_t left, uint32_t top, uint32_t width, uint32_t height,
              imgk_img_t* dst);
int imgk_rotate_ortho(const imgk_img_t* src, int deg, imgk_img_t* dst);
int imgk_flip(const imgk_img_t* src, int vertical, int horizontal, imgk_img_t* dst);
int imgk_affine(const imgk_img_t* src, const double m[4], double tx, double ty,
                const uint8_t bg[4], imgk_filter_t filter,
                uint32_t out_w, uint32_t out_h, imgk_img_t* dst);
int imgk_auto_orient(const imgk_img_t* src, uint32_t orientation, imgk_img_t* dst);

int imgk_convert_colorspace(const imgk_img_t* src, imgk_colorspace_t dst_cs, imgk_img_t* dst);
int imgk_blur(const imgk_img_t* src, double sigma, imgk_img_t* dst);
int imgk_sharpen(const imgk_img_t* src, double sigma, double flat, double jagged, imgk_img_t* dst);
int imgk_median(const imgk_img_t* src, uint32_t radius, imgk_img_t* dst);
int imgk_composite(const imgk_img_t* dst_in, const imgk_img_t* overlay,
                   int32_t left, int32_t top, imgk_blend_t blend, double opacity, int tile,
                   imgk_img_t* out);

int imgk_phash(const imgk_img_t* src, uint64_t* out_hash);
int imgk_dhash(const imgk_img_t* src, uint64_t* out_hash);
uint32_t imgk_hamming(uint64_t a, uint64_t b);

#ifdef __cplusplus
}
#endif

#endif
