#ifndef DYN_CANVASK_H
#define DYN_CANVASK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CANVASK_MAX_DIM     16384u
#define CANVASK_MAX_PIXELS  (64u * 1024u * 1024u)
#define CANVASK_MAX_STOPS   256u
#define CANVASK_MAX_DASH    256u
#define CANVASK_MAX_STACK   128u
#define CANVASK_MAX_FILTERS 16u

typedef enum {
    CANVASK_OK = 0,
    CANVASK_ERR_INVAL = -1,
    CANVASK_ERR_NOMEM = -2,
    CANVASK_ERR_LIMIT = -3,
    CANVASK_ERR_SYNTAX = -4,
    CANVASK_ERR_NOTFOUND = -5
} canvask_rc_t;

typedef enum {
    CANVASK_FILL_NONZERO = 0,
    CANVASK_FILL_EVENODD = 1
} canvask_fill_rule_t;

typedef enum {
    CANVASK_CAP_BUTT = 0,
    CANVASK_CAP_ROUND = 1,
    CANVASK_CAP_SQUARE = 2
} canvask_cap_t;

typedef enum {
    CANVASK_JOIN_MITER = 0,
    CANVASK_JOIN_ROUND = 1,
    CANVASK_JOIN_BEVEL = 2
} canvask_join_t;

typedef enum {
    CANVASK_COMP_SOURCE_OVER = 0,
    CANVASK_COMP_SOURCE_IN = 1,
    CANVASK_COMP_SOURCE_OUT = 2,
    CANVASK_COMP_SOURCE_ATOP = 3,
    CANVASK_COMP_DEST_OVER = 4,
    CANVASK_COMP_DEST_IN = 5,
    CANVASK_COMP_DEST_OUT = 6,
    CANVASK_COMP_DEST_ATOP = 7,
    CANVASK_COMP_LIGHTER = 8,
    CANVASK_COMP_COPY = 9,
    CANVASK_COMP_XOR = 10,
    CANVASK_COMP_MULTIPLY = 11,
    CANVASK_COMP_SCREEN = 12,
    CANVASK_COMP_OVERLAY = 13,
    CANVASK_COMP_DARKEN = 14,
    CANVASK_COMP_LIGHTEN = 15,
    CANVASK_COMP_COLOR_DODGE = 16,
    CANVASK_COMP_COLOR_BURN = 17,
    CANVASK_COMP_HARD_LIGHT = 18,
    CANVASK_COMP_SOFT_LIGHT = 19,
    CANVASK_COMP_DIFFERENCE = 20,
    CANVASK_COMP_EXCLUSION = 21,
    CANVASK_COMP_HUE = 22,
    CANVASK_COMP_SATURATION = 23,
    CANVASK_COMP_COLOR = 24,
    CANVASK_COMP_LUMINOSITY = 25
} canvask_comp_t;

typedef enum {
    CANVASK_PAINT_COLOR = 0,
    CANVASK_PAINT_LINEAR_GRAD = 1,
    CANVASK_PAINT_RADIAL_GRAD = 2,
    CANVASK_PAINT_CONIC_GRAD = 3,
    CANVASK_PAINT_PATTERN = 4
} canvask_paint_kind_t;

typedef enum {
    CANVASK_REPEAT_BOTH = 0,
    CANVASK_REPEAT_X = 1,
    CANVASK_REPEAT_Y = 2,
    CANVASK_REPEAT_NONE = 3
} canvask_repeat_t;

typedef enum {
    CANVASK_ALIGN_START = 0,
    CANVASK_ALIGN_END = 1,
    CANVASK_ALIGN_LEFT = 2,
    CANVASK_ALIGN_RIGHT = 3,
    CANVASK_ALIGN_CENTER = 4
} canvask_align_t;

typedef enum {
    CANVASK_BASE_ALPHABETIC = 0,
    CANVASK_BASE_TOP = 1,
    CANVASK_BASE_HANGING = 2,
    CANVASK_BASE_MIDDLE = 3,
    CANVASK_BASE_IDEOGRAPHIC = 4,
    CANVASK_BASE_BOTTOM = 5
} canvask_baseline_t;

typedef enum {
    CANVASK_DIR_LTR = 0,
    CANVASK_DIR_RTL = 1,
    CANVASK_DIR_INHERIT = 2
} canvask_dir_t;

typedef enum {
    CANVASK_SMOOTH_LOW = 0,
    CANVASK_SMOOTH_MEDIUM = 1,
    CANVASK_SMOOTH_HIGH = 2
} canvask_smooth_t;

typedef enum {
    CANVASK_FLT_NONE = 0,
    CANVASK_FLT_BLUR = 1,
    CANVASK_FLT_BRIGHTNESS = 2,
    CANVASK_FLT_CONTRAST = 3,
    CANVASK_FLT_DROP_SHADOW = 4,
    CANVASK_FLT_GRAYSCALE = 5,
    CANVASK_FLT_HUE_ROTATE = 6,
    CANVASK_FLT_INVERT = 7,
    CANVASK_FLT_OPACITY = 8,
    CANVASK_FLT_SATURATE = 9,
    CANVASK_FLT_SEPIA = 10
} canvask_filter_kind_t;

typedef struct {
    double m[16];
    int is_2d;
} canvask_mat_t;

typedef struct {
    double x, y, z, w;
} canvask_pt_t;

typedef struct {
    double x, y, width, height;
} canvask_rect_t;

typedef struct {
    canvask_pt_t p1, p2, p3, p4;
} canvask_quad_t;

typedef struct {
    uint8_t r, g, b, a;
} canvask_rgba_t;

typedef struct {
    int italic;
    int oblique;
    int small_caps;
    int weight;
    double size_px;
    double line_height;
    char family[128];
    char stretch[32];
} canvask_font_desc_t;

typedef struct {
    canvask_filter_kind_t kind;
    double amount;
    double dx, dy, blur;
    canvask_rgba_t color;
} canvask_filter_op_t;

typedef struct {
    canvask_filter_op_t ops[CANVASK_MAX_FILTERS];
    size_t count;
} canvask_filter_chain_t;

typedef struct {
    double offset;
    canvask_rgba_t color;
} canvask_grad_stop_t;

typedef struct {
    canvask_paint_kind_t kind;
    double x0, y0, r0, x1, y1, r1;
    double start_angle;
    canvask_grad_stop_t stops[CANVASK_MAX_STOPS];
    size_t nstops;
} canvask_grad_t;

typedef struct {
    uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    canvask_repeat_t repeat;
    canvask_mat_t transform;
} canvask_pattern_t;

typedef struct {
    canvask_paint_kind_t kind;
    canvask_rgba_t color;
    const canvask_grad_t* grad;
    const canvask_pattern_t* pat;
} canvask_paint_t;

typedef struct {
    uint8_t* cmds;
    size_t ncmds;
    size_t ccap;
    double* pts;
    size_t npts;
    size_t pcap;
    double cur_x, cur_y;
    double start_x, start_y;
    int has_cur;
} canvask_path_t;

typedef struct {
    double width;
    double actual_bb_left;
    double actual_bb_right;
    double actual_bb_ascent;
    double actual_bb_descent;
    double font_bb_ascent;
    double font_bb_descent;
    double em_height_ascent;
    double em_height_descent;
    double alphabetic_baseline;
    double hanging_baseline;
    double ideographic_baseline;
} canvask_text_metrics_t;

typedef struct {
    double line_width;
    canvask_cap_t line_cap;
    canvask_join_t line_join;
    double miter_limit;
    double dash[CANVASK_MAX_DASH];
    size_t ndash;
    double dash_offset;
    double global_alpha;
    canvask_comp_t comp;
    canvask_mat_t ctm;
    double shadow_blur;
    double shadow_ox;
    double shadow_oy;
    canvask_rgba_t shadow_color;
    int smoothing;
    canvask_smooth_t smooth_quality;
    canvask_font_desc_t font;
    canvask_align_t text_align;
    canvask_baseline_t text_baseline;
    canvask_dir_t direction;
    double letter_spacing;
    double word_spacing;
    canvask_filter_chain_t filter;
    uint8_t* clip_mask;
} canvask_state_t;

typedef struct canvask_font_reg canvask_font_reg_t;

typedef struct {
    uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    int has_alpha;
    canvask_state_t state;
    canvask_state_t* stack;
    size_t stack_len;
    size_t stack_cap;
    canvask_path_t path;
    canvask_font_reg_t* fonts;
} canvask_surface_t;

/* Geometry Interfaces Level 1 (DOMMatrix / DOMPoint / DOMRect / DOMQuad). */
void canvask_mat_identity(canvask_mat_t* m);
void canvask_mat_from_2d(canvask_mat_t* m, double a, double b, double c, double d, double e, double f);
int canvask_mat_parse_css(const char* s, canvask_mat_t* out);
void canvask_mat_mul(const canvask_mat_t* a, const canvask_mat_t* b, canvask_mat_t* out);
int canvask_mat_invert(const canvask_mat_t* m, canvask_mat_t* out);
void canvask_mat_translate(canvask_mat_t* m, double tx, double ty, double tz);
void canvask_mat_scale(canvask_mat_t* m, double sx, double sy, double sz, double ox, double oy, double oz);
void canvask_mat_rotate(canvask_mat_t* m, double rx_deg, double ry_deg, double rz_deg);
void canvask_mat_rotate_axis(canvask_mat_t* m, double x, double y, double z, double deg);
void canvask_mat_skew_x(canvask_mat_t* m, double deg);
void canvask_mat_skew_y(canvask_mat_t* m, double deg);
void canvask_mat_flip_x(canvask_mat_t* m);
void canvask_mat_flip_y(canvask_mat_t* m);
int canvask_mat_is_identity(const canvask_mat_t* m);
canvask_pt_t canvask_mat_transform_pt(const canvask_mat_t* m, canvask_pt_t p);
void canvask_mat_to_string(const canvask_mat_t* m, char* buf, size_t cap);

/* CSS Color 4, CSS Fonts 4 shorthand, CSS Filter parser & spec serializers. */
int canvask_parse_color(const char* s, canvask_rgba_t* out);
void canvask_format_color(canvask_rgba_t c, char* buf, size_t cap);
void canvask_font_default(canvask_font_desc_t* f);
int canvask_parse_font(const char* s, canvask_font_desc_t* out);
void canvask_format_font(const canvask_font_desc_t* f, char* buf, size_t cap);
int canvask_parse_filter(const char* s, canvask_filter_chain_t* out);
int canvask_parse_comp_op(const char* s, canvask_comp_t* out);
const char* canvask_comp_op_name(canvask_comp_t op);

/* Path2D construction, SVG path parser, hit-testing. */
void canvask_path_init(canvask_path_t* p);
void canvask_path_free(canvask_path_t* p);
void canvask_path_clear(canvask_path_t* p);
int canvask_path_clone(const canvask_path_t* src, canvask_path_t* dst);
int canvask_path_move_to(canvask_path_t* p, double x, double y);
int canvask_path_line_to(canvask_path_t* p, double x, double y);
int canvask_path_quad_to(canvask_path_t* p, double cpx, double cpy, double x, double y);
int canvask_path_bezier_to(canvask_path_t* p, double cp1x, double cp1y, double cp2x, double cp2y, double x, double y);
int canvask_path_close(canvask_path_t* p);
int canvask_path_rect(canvask_path_t* p, double x, double y, double w, double h);
int canvask_path_round_rect(canvask_path_t* p, double x, double y, double w, double h, const double radii[4]);
int canvask_path_arc(canvask_path_t* p, double cx, double cy, double r, double a0, double a1, int ccw);
int canvask_path_arc_to(canvask_path_t* p, double x1, double y1, double x2, double y2, double r);
int canvask_path_ellipse(canvask_path_t* p, double cx, double cy, double rx, double ry,
                         double rot, double a0, double a1, int ccw);
int canvask_path_parse_svg(canvask_path_t* p, const char* d);
int canvask_path_add_path(canvask_path_t* dst, const canvask_path_t* src, const canvask_mat_t* mat);
int canvask_path_hit_fill(const canvask_path_t* p, const canvask_mat_t* ctm,
                          double x, double y, canvask_fill_rule_t rule);
int canvask_path_hit_stroke(const canvask_path_t* p, const canvask_state_t* st, double x, double y);

/* Surface lifecycle, state stack, drawing, compositing, ImageData, drawImage. */
int canvask_surface_init(canvask_surface_t* s, uint32_t w, uint32_t h, int has_alpha);
void canvask_surface_free(canvask_surface_t* s);
int canvask_surface_resize(canvask_surface_t* s, uint32_t w, uint32_t h);
void canvask_surface_reset(canvask_surface_t* s);
int canvask_surface_save(canvask_surface_t* s);
int canvask_surface_restore(canvask_surface_t* s);

int canvask_fill_path(canvask_surface_t* s, const canvask_path_t* path,
                      const canvask_paint_t* paint, canvask_fill_rule_t rule);
int canvask_stroke_path(canvask_surface_t* s, const canvask_path_t* path,
                        const canvask_paint_t* paint);
int canvask_clip_path(canvask_surface_t* s, const canvask_path_t* path, canvask_fill_rule_t rule);
int canvask_fill_rect(canvask_surface_t* s, double x, double y, double w, double h,
                      const canvask_paint_t* paint);
int canvask_stroke_rect(canvask_surface_t* s, double x, double y, double w, double h,
                        const canvask_paint_t* paint);
void canvask_clear_rect(canvask_surface_t* s, double x, double y, double w, double h);

int canvask_get_image_data(const canvask_surface_t* s, int32_t sx, int32_t sy,
                           uint32_t sw, uint32_t sh, uint8_t* out_unpremul_rgba);
void canvask_put_image_data(canvask_surface_t* s, const uint8_t* unpremul_rgba,
                            uint32_t sw, uint32_t sh, int32_t dx, int32_t dy,
                            int32_t dirty_x, int32_t dirty_y, int32_t dirty_w, int32_t dirty_h);
int canvask_draw_image(canvask_surface_t* dst, const uint8_t* src_premul_rgba,
                       uint32_t src_w, uint32_t src_h,
                       double sx, double sy, double sw, double sh,
                       double dx, double dy, double dw, double dh);
void canvask_unpremul_surface(const canvask_surface_t* s, uint8_t* out_rgba);
void canvask_premul_rgba(const uint8_t* src_rgba, uint8_t* dst_premul, size_t npix);

/* Font registry, TrueType outline loader, text measurement & rendering. */
canvask_font_reg_t* canvask_font_reg_new(void);
void canvask_font_reg_free(canvask_font_reg_t* reg);
int canvask_font_reg_add(canvask_font_reg_t* reg, const char* family,
                         const uint8_t* sfnt_data, size_t len, int weight, int italic);
int canvask_font_reg_add_file(canvask_font_reg_t* reg, const char* family,
                              const char* path, int weight, int italic);
int canvask_font_reg_has(const canvask_font_reg_t* reg, const char* family);
void canvask_measure_text(const canvask_surface_t* s, const char* utf8, size_t len,
                          canvask_text_metrics_t* out);
int canvask_fill_text(canvask_surface_t* s, const char* utf8, size_t len,
                      double x, double y, double max_width, const canvask_paint_t* paint);
int canvask_stroke_text(canvask_surface_t* s, const char* utf8, size_t len,
                        double x, double y, double max_width, const canvask_paint_t* paint);

#ifdef __cplusplus
}
#endif

#endif
