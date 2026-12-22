#include "core/dyn-canvask.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_geom_and_css(void)
{
    canvask_mat_t m, inv, prod;
    assert(canvask_mat_parse_css("translate(10px, 20px) scale(2, 4)", &m) == CANVASK_OK);
    canvask_pt_t p = canvask_mat_transform_pt(&m, (canvask_pt_t){ 3, 5, 0, 1 });
    assert(fabs(p.x - 16.0) < 1e-9 && fabs(p.y - 40.0) < 1e-9);
    assert(canvask_mat_invert(&m, &inv) == CANVASK_OK);
    canvask_mat_mul(&m, &inv, &prod);
    assert(fabs(prod.m[0] - 1.0) < 1e-9 && fabs(prod.m[5] - 1.0) < 1e-9);

    canvask_rgba_t c;
    assert(canvask_parse_color("rebeccapurple", &c) == CANVASK_OK);
    assert(c.r == 0x66 && c.g == 0x33 && c.b == 0x99 && c.a == 255);
    assert(canvask_parse_color("rgb(255 128 0 / 50%)", &c) == CANVASK_OK);
    assert(c.r == 255 && c.g == 128 && c.b == 0 && c.a >= 127 && c.a <= 128);
    assert(canvask_parse_color("oklch(0.7 0.15 180)", &c) == CANVASK_OK);

    canvask_font_desc_t fd;
    assert(canvask_parse_font("bold italic 18px sans-serif", &fd) == CANVASK_OK);
    assert(fd.weight == 700 && fd.italic == 1 && fabs(fd.size_px - 18.0) < 1e-9);
}

static void test_raster_and_comp(void)
{
    canvask_surface_t s;
    assert(canvask_surface_init(&s, 32, 32, 1) == CANVASK_OK);
    canvask_paint_t p;
    memset(&p, 0, sizeof(p));
    p.kind = CANVASK_PAINT_COLOR;
    p.color = (canvask_rgba_t){ 200, 100, 50, 255 };
    assert(canvask_fill_rect(&s, 4, 4, 16, 16, &p) == CANVASK_OK);

    uint8_t px[4] = { 0 };
    assert(canvask_get_image_data(&s, 8, 8, 1, 1, px) == CANVASK_OK);
    assert(px[0] == 200 && px[1] == 100 && px[2] == 50 && px[3] == 255);

    canvask_clear_rect(&s, 4, 4, 16, 16);
    assert(canvask_get_image_data(&s, 8, 8, 1, 1, px) == CANVASK_OK);
    assert(px[3] == 0);

    canvask_path_t path;
    canvask_path_init(&path);
    assert(canvask_path_parse_svg(&path, "M 0 0 L 20 0 L 20 20 L 0 20 Z") == CANVASK_OK);
    assert(canvask_path_hit_fill(&path, &s.state.ctm, 10, 10, CANVASK_FILL_NONZERO) == 1);
    assert(canvask_path_hit_fill(&path, &s.state.ctm, 25, 10, CANVASK_FILL_NONZERO) == 0);
    canvask_path_free(&path);

    canvask_surface_free(&s);
}

int main(void)
{
    test_geom_and_css();
    test_raster_and_comp();
    printf("test_canvask_core: OK\n");
    return 0;
}
