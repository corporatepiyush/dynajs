#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-imgk.h"

static void make_gradient_rgba(uint32_t w, uint32_t h, imgk_img_t* out)
{
    out->width = w;
    out->height = h;
    out->channels = 4;
    out->colorspace = IMGK_CS_SRGB;
    assert(w <= 1024u && h <= 1024u);
    size_t npix = (size_t)w * h;
    out->data = (uint8_t*)calloc(npix, 4u);
    assert(out->data != NULL);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* p = out->data + ((size_t)y * w + x) * 4u;
            p[0] = (uint8_t)((x * 255u) / (w > 1 ? w - 1u : 1u));
            p[1] = (uint8_t)((y * 255u) / (h > 1 ? h - 1u : 1u));
            p[2] = (uint8_t)(((x + y) * 127u) / (w + h > 2 ? w + h - 2u : 1u));
            p[3] = ((x + y) % 7u == 0u) ? 180u : 255u;
        }
    }
}

static void make_opaque_gradient_rgb(uint32_t w, uint32_t h, imgk_img_t* out)
{
    out->width = w;
    out->height = h;
    out->channels = 3;
    out->colorspace = IMGK_CS_SRGB;
    assert(w <= 1024u && h <= 1024u);
    size_t npix = (size_t)w * h;
    out->data = (uint8_t*)calloc(npix, 3u);
    assert(out->data != NULL);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* p = out->data + ((size_t)y * w + x) * 3u;
            p[0] = (uint8_t)((x * 255u) / (w > 1 ? w - 1u : 1u));
            p[1] = (uint8_t)((y * 255u) / (h > 1 ? h - 1u : 1u));
            p[2] = (uint8_t)(64u + ((x ^ y) & 127u));
        }
    }
}

static void make_minimal_exif(uint8_t* buf, size_t* out_len, uint16_t ori)
{
    memset(buf, 0, 64);
    buf[0] = 'I'; buf[1] = 'I';
    buf[2] = 42; buf[3] = 0;
    buf[4] = 8;
    buf[8] = 1; buf[9] = 0;
    buf[10] = 0x12; buf[11] = 0x01;
    buf[12] = 3; buf[13] = 0;
    buf[14] = 1;
    buf[18] = (uint8_t)(ori & 0xFFu);
    buf[19] = (uint8_t)(ori >> 8);
    *out_len = 26;
}

static void test_png_jpeg_webp_gif_bmp_tiff_roundtrips(void)
{
    imgk_img_t src = { 0 };
    make_gradient_rgba(32, 24, &src);

    uint8_t exif[64];
    size_t exif_len = 0;
    make_minimal_exif(exif, &exif_len, 6);
    static const uint8_t fake_icc[16] = { 0,0,0,16,'a','c','s','p',0,0,0,0,1,2,3,4 };

    imgk_encode_opts_t eo = { 0 };
    eo.quality = 92;
    eo.compression_level = 6;
    eo.exif = exif;
    eo.exif_len = exif_len;
    eo.icc = fake_icc;
    eo.icc_len = sizeof(fake_icc);
    eo.orientation = 6;

    uint8_t* enc = NULL;
    size_t elen = 0;
    assert(imgk_encode(&src, IMGK_FMT_PNG, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_PNG);
    imgk_img_t dec = { 0 };
    imgk_meta_t meta = { 0 };
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 24 && dec.channels == 4);
    assert(memcmp(dec.data, src.data, 32u * 24u * 4u) == 0);
    assert(meta.orientation == 6);
    assert(meta.icc_len == sizeof(fake_icc));
    uint8_t* stripped = NULL;
    size_t slen = 0;
    assert(imgk_strip_container_metadata(enc, elen, &stripped, &slen) == IMGK_OK);
    imgk_meta_t smeta = { 0 };
    assert(imgk_probe(stripped, slen, &smeta) == IMGK_OK);
    assert(smeta.exif_len == 0 && smeta.icc_len == 0 && smeta.orientation == 1);
    imgk_meta_free(&smeta);
    free(stripped);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);

    assert(imgk_encode(&src, IMGK_FMT_WEBP, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_WEBP);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 24);
    assert(memcmp(dec.data, src.data, 32u * 24u * 4u) == 0);
    assert(meta.orientation == 6 && meta.icc_len == sizeof(fake_icc));
    assert(imgk_strip_container_metadata(enc, elen, &stripped, &slen) == IMGK_OK);
    assert(imgk_probe(stripped, slen, &smeta) == IMGK_OK);
    assert(smeta.exif_len == 0 && smeta.icc_len == 0);
    imgk_meta_free(&smeta);
    free(stripped);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);

    assert(imgk_encode(&src, IMGK_FMT_BMP, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_BMP);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 24);
    assert(memcmp(dec.data, src.data, 32u * 24u * 4u) == 0);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);

    assert(imgk_encode(&src, IMGK_FMT_TIFF, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_TIFF);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 24);
    assert(memcmp(dec.data, src.data, 32u * 24u * 4u) == 0);
    assert(meta.orientation == 6 && meta.icc_len == sizeof(fake_icc));
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);

    eo.compression_level = -2;
    assert(imgk_encode(&src, IMGK_FMT_TIFF, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(memcmp(dec.data, src.data, 32u * 24u * 4u) == 0);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);
    eo.compression_level = 6;

    assert(imgk_encode(&src, IMGK_FMT_GIF, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_GIF);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 24);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);
    imgk_img_free(&src);

    imgk_img_t rgb = { 0 };
    make_opaque_gradient_rgb(32, 32, &rgb);
    eo.subsampling_420 = 1;
    assert(imgk_encode(&rgb, IMGK_FMT_JPEG, &eo, &enc, &elen) == IMGK_OK);
    assert(imgk_detect(enc, elen) == IMGK_FMT_JPEG);
    assert(imgk_decode(enc, elen, &dec, &meta) == IMGK_OK);
    assert(dec.width == 32 && dec.height == 32);
    assert(meta.orientation == 6 && meta.icc_len == sizeof(fake_icc));
    double mse = 0.0;
    for (size_t i = 0; i < 32u * 32u; i++) {
        for (int c = 0; c < 3; c++) {
            double d = (double)dec.data[i * 4u + (size_t)c] - (double)rgb.data[i * 3u + (size_t)c];
            mse += d * d;
        }
    }
    mse /= (32.0 * 32.0 * 3.0);
    assert(mse < 120.0);
    assert(imgk_strip_container_metadata(enc, elen, &stripped, &slen) == IMGK_OK);
    assert(imgk_probe(stripped, slen, &smeta) == IMGK_OK);
    assert(smeta.exif_len == 0 && smeta.icc_len == 0);
    imgk_meta_free(&smeta);
    free(stripped);
    imgk_meta_free(&meta);
    imgk_img_free(&dec);
    free(enc);
    imgk_img_free(&rgb);
}

static void test_avif_probe_and_limits(void)
{
    static const uint8_t avif_box[] = {
        0,0,0,20, 'f','t','y','p', 'a','v','i','f', 0,0,0,0, 'm','i','f','1',
        0,0,0,48, 'm','e','t','a', 0,0,0,0,
        0,0,0,36, 'i','p','r','p',
        0,0,0,28, 'i','p','c','o',
        0,0,0,20, 'i','s','p','e', 0,0,0,0, 0,0,2,128, 0,0,1,224
    };
    imgk_meta_t m = { 0 };
    assert(imgk_detect(avif_box, sizeof(avif_box)) == IMGK_FMT_AVIF);
    assert(imgk_probe(avif_box, sizeof(avif_box), &m) == IMGK_OK);
    assert(m.format == IMGK_FMT_AVIF && m.width == 640 && m.height == 480);
    imgk_meta_free(&m);

    imgk_img_t tmp = { 0 };
    assert(imgk_decode(avif_box, sizeof(avif_box), &tmp, NULL) == IMGK_ERR_UNSUPPORTED);
    uint8_t bad[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    assert(imgk_decode(bad, sizeof(bad), &tmp, NULL) == IMGK_ERR_FORMAT);
}

static void test_ops_resample_geometry_color_filters(void)
{
    imgk_img_t src = { 0 }, rs = { 0 }, cr = { 0 }, r90 = { 0 }, aff = { 0 };
    make_gradient_rgba(40, 30, &src);

    imgk_resize_opts_t ro = { 0 };
    ro.width = 80; ro.height = 60;
    ro.fit = IMGK_FIT_FILL;
    ro.filter = IMGK_FILTER_LANCZOS3;
    ro.linear_light = 1;
    assert(imgk_resize(&src, &ro, &rs) == IMGK_OK);
    assert(rs.width == 80 && rs.height == 60);
    assert(imgk_crop(&rs, 10, 10, 20, 15, &cr) == IMGK_OK);
    assert(cr.width == 20 && cr.height == 15);
    assert(imgk_rotate_ortho(&cr, 90, &r90) == IMGK_OK);
    assert(r90.width == 15 && r90.height == 20);

    double mat[4] = { 0.8660254, -0.5, 0.5, 0.8660254 };
    uint8_t bg[4] = { 0, 0, 0, 255 };
    assert(imgk_affine(&src, mat, 0.0, 0.0, bg, IMGK_FILTER_BICUBIC, 0, 0, &aff) == IMGK_OK);
    assert(aff.width > 40 && aff.height > 30);

    imgk_img_t lab = { 0 }, back = { 0 }, hsl = { 0 }, cmyk = { 0 }, back_cmyk = { 0 };
    assert(imgk_convert_colorspace(&src, IMGK_CS_CIELAB, &lab) == IMGK_OK);
    assert(imgk_convert_colorspace(&lab, IMGK_CS_SRGB, &back) == IMGK_OK);
    assert(imgk_convert_colorspace(&src, IMGK_CS_HSL, &hsl) == IMGK_OK);
    assert(imgk_convert_colorspace(&src, IMGK_CS_CMYK, &cmyk) == IMGK_OK);
    assert(imgk_convert_colorspace(&cmyk, IMGK_CS_SRGB, &back_cmyk) == IMGK_OK);
    assert(back.width == src.width && back_cmyk.width == src.width);

    imgk_img_t bl = { 0 }, sh = { 0 }, md = { 0 }, co = { 0 };
    assert(imgk_blur(&src, 1.5, &bl) == IMGK_OK);
    assert(imgk_sharpen(&src, 1.0, 1.0, 2.0, &sh) == IMGK_OK);
    assert(imgk_median(&src, 1, &md) == IMGK_OK);
    assert(imgk_composite(&src, &cr, 5, 5, IMGK_BLEND_MULTIPLY, 0.8, 0, &co) == IMGK_OK);

    uint64_t p1 = 0, p2 = 0, d1 = 0, d2 = 0;
    assert(imgk_phash(&src, &p1) == IMGK_OK);
    assert(imgk_phash(&rs, &p2) == IMGK_OK);
    assert(imgk_dhash(&src, &d1) == IMGK_OK);
    assert(imgk_dhash(&rs, &d2) == IMGK_OK);
    assert(imgk_hamming(p1, p2) <= 10u);
    assert(imgk_hamming(d1, d2) <= 10u);

    imgk_img_free(&co);
    imgk_img_free(&md);
    imgk_img_free(&sh);
    imgk_img_free(&bl);
    imgk_img_free(&back_cmyk);
    imgk_img_free(&cmyk);
    imgk_img_free(&hsl);
    imgk_img_free(&back);
    imgk_img_free(&lab);
    imgk_img_free(&aff);
    imgk_img_free(&r90);
    imgk_img_free(&cr);
    imgk_img_free(&rs);
    imgk_img_free(&src);
}

int main(void)
{
    test_png_jpeg_webp_gif_bmp_tiff_roundtrips();
    test_avif_probe_and_limits();
    test_ops_resample_geometry_color_filters();
    printf("test_imgk_core: ok\n");
    return 0;
}
