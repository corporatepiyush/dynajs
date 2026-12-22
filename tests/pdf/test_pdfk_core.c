#include "dyn-pdfk.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_write_and_read(void)
{
    pdfk_writer_t* w = pdfk_writer_new(1);
    assert(w != NULL);
    assert(pdfk_writer_set_meta(w, "title", "Test PDF") == PDFK_OK);
    assert(pdfk_writer_set_meta(w, "author", "DynaJS") == PDFK_OK);
    int p0 = pdfk_writer_add_page(w, 612.0, 792.0);
    int p1 = pdfk_writer_add_page(w, 595.28, 841.89);
    assert(p0 == 0 && p1 == 1);
    assert(pdfk_page_draw_text(w, 0, "Hello PDF World", 15, 72.0, 720.0, "Helvetica", 18.0, (pdfk_rgb_t){ 0, 0, 0 }, 0.0) == PDFK_OK);
    assert(pdfk_page_draw_rect(w, 0, 50, 600, 200, 80, 1, (pdfk_rgb_t){ 0.2, 0.4, 0.8 }, 1, (pdfk_rgb_t){ 0, 0, 0 }, 1.5) == PDFK_OK);
    assert(pdfk_page_draw_circle(w, 0, 300, 400, 40, 1, (pdfk_rgb_t){ 0.9, 0.1, 0.1 }, 0, (pdfk_rgb_t){ 0, 0, 0 }, 1.0) == PDFK_OK);
    assert(pdfk_page_draw_line(w, 0, 50, 50, 500, 50, (pdfk_rgb_t){ 0, 0, 0 }, 1.0) == PDFK_OK);
    assert(pdfk_page_add_link(w, 0, 72, 700, 100, 20, "https://example.com") == PDFK_OK);
    assert(pdfk_page_add_field(w, 0, "username", 0, 72, 500, 180, 24, "alice", 0) == PDFK_OK);
    assert(pdfk_page_add_field(w, 0, "agree", 1, 72, 460, 16, 16, NULL, 1) == PDFK_OK);

    uint8_t rgba[4 * 4 * 4];
    memset(rgba, 128, sizeof(rgba));
    rgba[3] = 200;
    int img = pdfk_writer_embed_rgba(w, rgba, 4, 4);
    assert(img == 0);
    assert(pdfk_page_draw_image(w, 1, img, 50, 500, 100, 100) == PDFK_OK);
    assert(pdfk_page_draw_text(w, 1, "Second Page Content", 19, 72.0, 750.0, "Courier", 12.0, (pdfk_rgb_t){ 0, 0, 0 }, 0.0) == PDFK_OK);
    assert(pdfk_writer_add_bookmark(w, "Intro", 0, 792.0) == PDFK_OK);
    assert(pdfk_writer_add_bookmark(w, "Chapter 2", 1, 841.89) == PDFK_OK);

    uint8_t* pdf = NULL;
    size_t plen = 0u;
    assert(pdfk_writer_save(w, &pdf, &plen) == PDFK_OK);
    assert(pdf != NULL && plen > 200u);
    assert(memcmp(pdf, "%PDF-1.7", 8) == 0);
    pdfk_writer_free(w);

    pdfk_reader_t* r = pdfk_reader_open(pdf, plen);
    assert(r != NULL);
    assert(pdfk_reader_page_count(r) == 2u);
    double rw = 0, rh = 0;
    assert(pdfk_reader_page_size(r, 0, &rw, &rh) == PDFK_OK);
    assert(fabs(rw - 612.0) < 0.01 && fabs(rh - 792.0) < 0.01);
    const pdfk_meta_t* m = pdfk_reader_meta(r);
    assert(m->title && strcmp(m->title, "Test PDF") == 0);
    assert(m->author && strcmp(m->author, "DynaJS") == 0);

    char* t0 = NULL; size_t l0 = 0u;
    assert(pdfk_reader_extract_text(r, 0, &t0, &l0) == PDFK_OK);
    assert(strstr(t0, "Hello PDF World") != NULL);
    free(t0);

    char* t1 = NULL; size_t l1 = 0u;
    assert(pdfk_reader_extract_text(r, 1, &t1, &l1) == PDFK_OK);
    assert(strstr(t1, "Second Page Content") != NULL);
    free(t1);

    assert(pdfk_reader_bookmark_count(r) == 2u);
    assert(strcmp(pdfk_reader_bookmark(r, 0)->title, "Intro") == 0);
    assert(pdfk_reader_bookmark(r, 1)->page_idx == 1u);

    assert(pdfk_reader_field_count(r) == 2u);
    assert(strcmp(pdfk_reader_field(r, 0)->name, "username") == 0);
    assert(strcmp(pdfk_reader_field(r, 0)->value, "alice") == 0);
    assert(pdfk_reader_field(r, 1)->is_checkbox == 1 && pdfk_reader_field(r, 1)->checked == 1);

    pdfk_reader_free(r);

    const uint8_t* docs[2] = { pdf, pdf };
    size_t lens[2] = { plen, plen };
    uint8_t* merged = NULL; size_t mlen = 0u;
    assert(pdfk_merge(docs, lens, 2u, &merged, &mlen) == PDFK_OK);
    pdfk_reader_t* mr = pdfk_reader_open(merged, mlen);
    assert(mr && pdfk_reader_page_count(mr) == 4u);
    pdfk_reader_free(mr);

    uint32_t sel[2] = { 3u, 0u };
    uint8_t* split = NULL; size_t slen = 0u;
    assert(pdfk_extract_pages(merged, mlen, sel, 2u, &split, &slen) == PDFK_OK);
    pdfk_reader_t* sr = pdfk_reader_open(split, slen);
    assert(sr && pdfk_reader_page_count(sr) == 2u);
    char* st0 = NULL; size_t stl0 = 0u;
    assert(pdfk_reader_extract_text(sr, 0, &st0, &stl0) == PDFK_OK);
    assert(strstr(st0, "Second Page Content") != NULL);
    free(st0);
    pdfk_reader_free(sr);

    free(split);
    free(merged);
    free(pdf);
}

int main(void)
{
    test_write_and_read();
    printf("test_pdfk_core: all passed\n");
    return 0;
}
