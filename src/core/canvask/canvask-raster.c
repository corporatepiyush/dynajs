#include "../dyn-canvask.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum {
    CMD_MOVE = 0,
    CMD_LINE = 1,
    CMD_QUAD = 2,
    CMD_CUBIC = 3,
    CMD_CLOSE = 4
};

static uint8_t clamp_u8_d(double v)
{
    if (!isfinite(v) || v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return (uint8_t)(v + 0.5);
}

static double clamp01_d(double v)
{
    if (!isfinite(v) || v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v;
}

static int ck_alloc_bytes(size_t count, size_t elem, int zero, void** out)
{
    if (count == 0) count = 1u;
    if (elem == 0 || count > SIZE_MAX / elem) return CANVASK_ERR_NOMEM;
    size_t sz = count * elem;
    void* p = zero ? calloc(1u, sz) : malloc(sz);
    if (!p) return CANVASK_ERR_NOMEM;
    *out = p;
    return CANVASK_OK;
}

static int path_reserve(canvask_path_t* p, size_t add_c, size_t add_p)
{
    if (p->ncmds + add_c > p->ccap) {
        if (p->ccap > SIZE_MAX / 2u) return CANVASK_ERR_NOMEM;
        size_t nc = (p->ccap < 32u) ? 64u : (p->ccap * 2u);
        while (nc < p->ncmds + add_c) {
            if (nc > SIZE_MAX / 2u) return CANVASK_ERR_NOMEM;
            nc *= 2u;
        }
        uint8_t* np = (uint8_t*)realloc(p->cmds, nc);
        if (!np) return CANVASK_ERR_NOMEM;
        p->cmds = np;
        p->ccap = nc;
    }
    if (p->npts + add_p > p->pcap) {
        if (p->pcap > SIZE_MAX / 2u) return CANVASK_ERR_NOMEM;
        size_t nc = (p->pcap < 64u) ? 128u : (p->pcap * 2u);
        while (nc < p->npts + add_p) {
            if (nc > SIZE_MAX / 2u) return CANVASK_ERR_NOMEM;
            nc *= 2u;
        }
        if (nc > SIZE_MAX / sizeof(double)) return CANVASK_ERR_NOMEM;
        size_t bytes = nc * sizeof(double);
        double* np = (double*)realloc(p->pts, bytes);
        if (!np) return CANVASK_ERR_NOMEM;
        p->pts = np;
        p->pcap = nc;
    }
    return CANVASK_OK;
}

void canvask_path_init(canvask_path_t* p)
{
    memset(p, 0, sizeof(*p));
}

void canvask_path_free(canvask_path_t* p)
{
    if (!p) return;
    free(p->cmds);
    free(p->pts);
    memset(p, 0, sizeof(*p));
}

void canvask_path_clear(canvask_path_t* p)
{
    if (!p) return;
    p->ncmds = 0;
    p->npts = 0;
    p->has_cur = 0;
}

int canvask_path_clone(const canvask_path_t* src, canvask_path_t* dst)
{
    canvask_path_init(dst);
    if (!src || src->ncmds == 0) return CANVASK_OK;
    if (path_reserve(dst, src->ncmds, src->npts) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    memcpy(dst->cmds, src->cmds, src->ncmds);
    if (src->npts) memcpy(dst->pts, src->pts, src->npts * sizeof(double));
    dst->ncmds = src->ncmds;
    dst->npts = src->npts;
    dst->cur_x = src->cur_x; dst->cur_y = src->cur_y;
    dst->start_x = src->start_x; dst->start_y = src->start_y;
    dst->has_cur = src->has_cur;
    return CANVASK_OK;
}

int canvask_path_move_to(canvask_path_t* p, double x, double y)
{
    if (!isfinite(x) || !isfinite(y)) return CANVASK_OK;
    if (path_reserve(p, 1u, 2u) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    p->cmds[p->ncmds++] = CMD_MOVE;
    p->pts[p->npts++] = x;
    p->pts[p->npts++] = y;
    p->cur_x = p->start_x = x;
    p->cur_y = p->start_y = y;
    p->has_cur = 1;
    return CANVASK_OK;
}

int canvask_path_line_to(canvask_path_t* p, double x, double y)
{
    if (!isfinite(x) || !isfinite(y)) return CANVASK_OK;
    if (!p->has_cur) return canvask_path_move_to(p, x, y);
    if (path_reserve(p, 1u, 2u) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    p->cmds[p->ncmds++] = CMD_LINE;
    p->pts[p->npts++] = x;
    p->pts[p->npts++] = y;
    p->cur_x = x; p->cur_y = y;
    return CANVASK_OK;
}

int canvask_path_quad_to(canvask_path_t* p, double cpx, double cpy, double x, double y)
{
    if (!isfinite(cpx) || !isfinite(cpy) || !isfinite(x) || !isfinite(y)) return CANVASK_OK;
    if (!p->has_cur) {
        if (canvask_path_move_to(p, cpx, cpy) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    }
    if (path_reserve(p, 1u, 4u) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    p->cmds[p->ncmds++] = CMD_QUAD;
    p->pts[p->npts++] = cpx; p->pts[p->npts++] = cpy;
    p->pts[p->npts++] = x;   p->pts[p->npts++] = y;
    p->cur_x = x; p->cur_y = y;
    return CANVASK_OK;
}

int canvask_path_bezier_to(canvask_path_t* p, double cp1x, double cp1y, double cp2x, double cp2y, double x, double y)
{
    if (!isfinite(cp1x) || !isfinite(cp1y) || !isfinite(cp2x) || !isfinite(cp2y) || !isfinite(x) || !isfinite(y))
        return CANVASK_OK;
    if (!p->has_cur) {
        if (canvask_path_move_to(p, cp1x, cp1y) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    }
    if (path_reserve(p, 1u, 6u) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    p->cmds[p->ncmds++] = CMD_CUBIC;
    p->pts[p->npts++] = cp1x; p->pts[p->npts++] = cp1y;
    p->pts[p->npts++] = cp2x; p->pts[p->npts++] = cp2y;
    p->pts[p->npts++] = x;    p->pts[p->npts++] = y;
    p->cur_x = x; p->cur_y = y;
    return CANVASK_OK;
}

int canvask_path_close(canvask_path_t* p)
{
    if (!p->has_cur) return CANVASK_OK;
    if (path_reserve(p, 1u, 0u) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    p->cmds[p->ncmds++] = CMD_CLOSE;
    p->cur_x = p->start_x;
    p->cur_y = p->start_y;
    return CANVASK_OK;
}

int canvask_path_rect(canvask_path_t* p, double x, double y, double w, double h)
{
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return CANVASK_OK;
    int rc = canvask_path_move_to(p, x, y);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x + w, y);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x + w, y + h);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x, y + h);
    if (rc == CANVASK_OK) rc = canvask_path_close(p);
    return rc;
}

int canvask_path_ellipse(canvask_path_t* p, double cx, double cy, double rx, double ry,
                         double rot, double a0, double a1, int ccw)
{
    if (!isfinite(cx) || !isfinite(cy) || !isfinite(rx) || !isfinite(ry)
        || !isfinite(rot) || !isfinite(a0) || !isfinite(a1)) return CANVASK_OK;
    if (rx < 0.0 || ry < 0.0) return CANVASK_ERR_INVAL;
    double sweep = a1 - a0;
    if (!ccw) {
        if (sweep >= 2.0 * M_PI) sweep = 2.0 * M_PI;
        else if (sweep < 0.0) {
            sweep = fmod(sweep, 2.0 * M_PI) + 2.0 * M_PI;
        }
    } else {
        if (sweep <= -2.0 * M_PI) sweep = -2.0 * M_PI;
        else if (sweep > 0.0) {
            sweep = fmod(sweep, 2.0 * M_PI) - 2.0 * M_PI;
        }
    }
    double cr = cos(rot), sr = sin(rot);
    double sx = cx + rx * cos(a0) * cr - ry * sin(a0) * sr;
    double sy = cy + rx * cos(a0) * sr + ry * sin(a0) * cr;
    int rc = p->has_cur ? canvask_path_line_to(p, sx, sy) : canvask_path_move_to(p, sx, sy);
    if (rc != CANVASK_OK) return rc;

    int segs = (int)ceil(fabs(sweep) / (M_PI * 0.5));
    if (segs < 1) segs = 1;
    if (segs > 16) segs = 16;
    double da = sweep / (double)segs;
    double k = (4.0 / 3.0) * tan(da * 0.25);
    for (int i = 0; i < segs; i++) {
        double t0 = a0 + da * (double)i;
        double t1 = t0 + da;
        double c0 = cos(t0), s0 = sin(t0), c1 = cos(t1), s1 = sin(t1);
        double p1x = rx * (c0 - k * s0), p1y = ry * (s0 + k * c0);
        double p2x = rx * (c1 + k * s1), p2y = ry * (s1 - k * c1);
        double ex = rx * c1, ey = ry * s1;
        rc = canvask_path_bezier_to(p,
            cx + p1x * cr - p1y * sr, cy + p1x * sr + p1y * cr,
            cx + p2x * cr - p2y * sr, cy + p2x * sr + p2y * cr,
            cx + ex * cr - ey * sr,   cy + ex * sr + ey * cr);
        if (rc != CANVASK_OK) return rc;
    }
    return CANVASK_OK;
}

int canvask_path_arc(canvask_path_t* p, double cx, double cy, double r, double a0, double a1, int ccw)
{
    return canvask_path_ellipse(p, cx, cy, r, r, 0.0, a0, a1, ccw);
}

int canvask_path_arc_to(canvask_path_t* p, double x1, double y1, double x2, double y2, double r)
{
    if (!isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2) || !isfinite(r)) return CANVASK_OK;
    if (r < 0.0) return CANVASK_ERR_INVAL;
    if (!p->has_cur) return canvask_path_move_to(p, x1, y1);
    double x0 = p->cur_x, y0 = p->cur_y;
    double dx0 = x0 - x1, dy0 = y0 - y1;
    double dx2 = x2 - x1, dy2 = y2 - y1;
    double l0 = hypot(dx0, dy0), l2 = hypot(dx2, dy2);
    if (r == 0.0 || l0 < 1e-9 || l2 < 1e-9) return canvask_path_line_to(p, x1, y1);
    dx0 /= l0; dy0 /= l0; dx2 /= l2; dy2 /= l2;
    double cross = dx0 * dy2 - dy0 * dx2;
    if (fabs(cross) < 1e-9) return canvask_path_line_to(p, x1, y1);
    double dot = dx0 * dx2 + dy0 * dy2;
    double half_ang = acos(clamp01_d((dot + 1.0) * 0.5) * 2.0 - 1.0) * 0.5;
    double t = r / tan(half_ang);
    double tx0 = x1 + dx0 * t, ty0 = y1 + dy0 * t;
    double tx2 = x1 + dx2 * t, ty2 = y1 + dy2 * t;
    double bx = dx0 + dx2, by = dy0 + dy2;
    double bl = hypot(bx, by);
    double d_c = r / sin(half_ang);
    double cx = x1 + (bx / bl) * d_c;
    double cy = y1 + (by / bl) * d_c;
    double a0 = atan2(ty0 - cy, tx0 - cx);
    double a1 = atan2(ty2 - cy, tx2 - cx);
    int ccw = (cross > 0.0) ? 1 : 0;
    int rc = canvask_path_line_to(p, tx0, ty0);
    if (rc == CANVASK_OK) rc = canvask_path_arc(p, cx, cy, r, a0, a1, ccw);
    return rc;
}

int canvask_path_round_rect(canvask_path_t* p, double x, double y, double w, double h, const double radii[4])
{
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return CANVASK_OK;
    double r[4] = { 0, 0, 0, 0 };
    if (radii) {
        for (int i = 0; i < 4; i++) {
            if (radii[i] < 0.0) return CANVASK_ERR_INVAL;
            r[i] = isfinite(radii[i]) ? radii[i] : 0.0;
        }
    }
    double aw = fabs(w), ah = fabs(h);
    double s = 1.0;
    if (r[0] + r[1] > aw && r[0] + r[1] > 0.0) { double k = aw / (r[0] + r[1]); if (k < s) s = k; }
    if (r[2] + r[3] > aw && r[2] + r[3] > 0.0) { double k = aw / (r[2] + r[3]); if (k < s) s = k; }
    if (r[0] + r[3] > ah && r[0] + r[3] > 0.0) { double k = ah / (r[0] + r[3]); if (k < s) s = k; }
    if (r[1] + r[2] > ah && r[1] + r[2] > 0.0) { double k = ah / (r[1] + r[2]); if (k < s) s = k; }
    for (int i = 0; i < 4; i++) r[i] *= s;
    double x0 = w >= 0 ? x : x + w, y0 = h >= 0 ? y : y + h;
    double x1 = x0 + aw, y1 = y0 + ah;
    int rc = canvask_path_move_to(p, x0 + r[0], y0);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x1 - r[1], y0);
    if (rc == CANVASK_OK && r[1] > 0.0) rc = canvask_path_arc(p, x1 - r[1], y0 + r[1], r[1], -M_PI * 0.5, 0.0, 0);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x1, y1 - r[2]);
    if (rc == CANVASK_OK && r[2] > 0.0) rc = canvask_path_arc(p, x1 - r[2], y1 - r[2], r[2], 0.0, M_PI * 0.5, 0);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x0 + r[3], y1);
    if (rc == CANVASK_OK && r[3] > 0.0) rc = canvask_path_arc(p, x0 + r[3], y1 - r[3], r[3], M_PI * 0.5, M_PI, 0);
    if (rc == CANVASK_OK) rc = canvask_path_line_to(p, x0, y0 + r[0]);
    if (rc == CANVASK_OK && r[0] > 0.0) rc = canvask_path_arc(p, x0 + r[0], y0 + r[0], r[0], M_PI, M_PI * 1.5, 0);
    if (rc == CANVASK_OK) rc = canvask_path_close(p);
    return rc;
}

static void svg_skip_sep(const char** s)
{
    while (**s && (isspace((unsigned char)**s) || **s == ',')) (*s)++;
}

static int svg_next_num(const char** s, double* out)
{
    svg_skip_sep(s);
    if (!**s) return 0;
    char* end = NULL;
    double v = strtod(*s, &end);
    if (end == *s) return 0;
    *s = end;
    *out = v;
    return 1;
}

int canvask_path_parse_svg(canvask_path_t* p, const char* d)
{
    if (!p || !d) return CANVASK_OK;
    const char* s = d;
    char cmd = 0;
    double cx = 0, cy = 0, cpx = 0, cpy = 0;
    int last_cubic = 0, last_quad = 0;
    while (*s) {
        svg_skip_sep(&s);
        if (!*s) break;
        if (isalpha((unsigned char)*s)) {
            cmd = *s++;
        } else if (!cmd) {
            break;
        }
        int rel = islower((unsigned char)cmd);
        char up = (char)toupper((unsigned char)cmd);
        if (up == 'Z') {
            canvask_path_close(p);
            cx = p->cur_x; cy = p->cur_y;
            last_cubic = last_quad = 0;
            cmd = 0;
        } else if (up == 'M') {
            double x, y;
            if (!svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x += cx; y += cy; }
            canvask_path_move_to(p, x, y);
            cx = x; cy = y;
            cmd = rel ? 'l' : 'L';
            last_cubic = last_quad = 0;
        } else if (up == 'L') {
            double x, y;
            if (!svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x += cx; y += cy; }
            canvask_path_line_to(p, x, y);
            cx = x; cy = y;
            last_cubic = last_quad = 0;
        } else if (up == 'H') {
            double x;
            if (!svg_next_num(&s, &x)) break;
            if (rel) x += cx;
            canvask_path_line_to(p, x, cy);
            cx = x;
            last_cubic = last_quad = 0;
        } else if (up == 'V') {
            double y;
            if (!svg_next_num(&s, &y)) break;
            if (rel) y += cy;
            canvask_path_line_to(p, cx, y);
            cy = y;
            last_cubic = last_quad = 0;
        } else if (up == 'C') {
            double x1, y1, x2, y2, x, y;
            if (!svg_next_num(&s, &x1) || !svg_next_num(&s, &y1)
                || !svg_next_num(&s, &x2) || !svg_next_num(&s, &y2)
                || !svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x1 += cx; y1 += cy; x2 += cx; y2 += cy; x += cx; y += cy; }
            canvask_path_bezier_to(p, x1, y1, x2, y2, x, y);
            cpx = x2; cpy = y2; cx = x; cy = y;
            last_cubic = 1; last_quad = 0;
        } else if (up == 'S') {
            double x2, y2, x, y;
            if (!svg_next_num(&s, &x2) || !svg_next_num(&s, &y2)
                || !svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x2 += cx; y2 += cy; x += cx; y += cy; }
            double x1 = last_cubic ? (2.0 * cx - cpx) : cx;
            double y1 = last_cubic ? (2.0 * cy - cpy) : cy;
            canvask_path_bezier_to(p, x1, y1, x2, y2, x, y);
            cpx = x2; cpy = y2; cx = x; cy = y;
            last_cubic = 1; last_quad = 0;
        } else if (up == 'Q') {
            double x1, y1, x, y;
            if (!svg_next_num(&s, &x1) || !svg_next_num(&s, &y1)
                || !svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x1 += cx; y1 += cy; x += cx; y += cy; }
            canvask_path_quad_to(p, x1, y1, x, y);
            cpx = x1; cpy = y1; cx = x; cy = y;
            last_quad = 1; last_cubic = 0;
        } else if (up == 'T') {
            double x, y;
            if (!svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x += cx; y += cy; }
            double x1 = last_quad ? (2.0 * cx - cpx) : cx;
            double y1 = last_quad ? (2.0 * cy - cpy) : cy;
            canvask_path_quad_to(p, x1, y1, x, y);
            cpx = x1; cpy = y1; cx = x; cy = y;
            last_quad = 1; last_cubic = 0;
        } else if (up == 'A') {
            double rx, ry, rot_deg, large_f, sweep_f, x, y;
            if (!svg_next_num(&s, &rx) || !svg_next_num(&s, &ry) || !svg_next_num(&s, &rot_deg)
                || !svg_next_num(&s, &large_f) || !svg_next_num(&s, &sweep_f)
                || !svg_next_num(&s, &x) || !svg_next_num(&s, &y)) break;
            if (rel) { x += cx; y += cy; }
            rx = fabs(rx); ry = fabs(ry);
            if (rx < 1e-9 || ry < 1e-9) {
                canvask_path_line_to(p, x, y);
            } else {
                double phi = rot_deg * (M_PI / 180.0);
                double cp = cos(phi), sp = sin(phi);
                double dx2 = (cx - x) * 0.5, dy2 = (cy - y) * 0.5;
                double x1p = cp * dx2 + sp * dy2, y1p = -sp * dx2 + cp * dy2;
                double lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
                if (lam > 1.0) { double sq = sqrt(lam); rx *= sq; ry *= sq; }
                double num = rx*rx*ry*ry - rx*rx*y1p*y1p - ry*ry*x1p*x1p;
                double den = rx*rx*y1p*y1p + ry*ry*x1p*x1p;
                double fac = (den > 1e-12 && num > 0.0) ? sqrt(num / den) : 0.0;
                if ((large_f != 0.0) == (sweep_f != 0.0)) fac = -fac;
                double cxp = fac * (rx * y1p / ry), cyp = fac * (-ry * x1p / rx);
                double acx = cp * cxp - sp * cyp + (cx + x) * 0.5;
                double acy = sp * cxp + cp * cyp + (cy + y) * 0.5;
                double a0 = atan2((y1p - cyp) / ry, (x1p - cxp) / rx);
                double a1 = atan2((-y1p - cyp) / ry, (-x1p - cxp) / rx);
                canvask_path_ellipse(p, acx, acy, rx, ry, phi, a0, a1, sweep_f == 0.0);
            }
            cx = x; cy = y;
            last_cubic = last_quad = 0;
        } else {
            break;
        }
    }
    return CANVASK_OK;
}

int canvask_path_add_path(canvask_path_t* dst, const canvask_path_t* src, const canvask_mat_t* mat)
{
    if (!dst || !src || src->ncmds == 0) return CANVASK_OK;
    size_t pi = 0;
    for (size_t i = 0; i < src->ncmds; i++) {
        uint8_t c = src->cmds[i];
        if (c == CMD_MOVE || c == CMD_LINE) {
            double x = src->pts[pi++], y = src->pts[pi++];
            if (mat) { canvask_pt_t r = canvask_mat_transform_pt(mat, (canvask_pt_t){x, y, 0, 1}); x = r.x; y = r.y; }
            int rc = (c == CMD_MOVE) ? canvask_path_move_to(dst, x, y) : canvask_path_line_to(dst, x, y);
            if (rc != CANVASK_OK) return rc;
        } else if (c == CMD_QUAD) {
            double x1 = src->pts[pi++], y1 = src->pts[pi++];
            double x2 = src->pts[pi++], y2 = src->pts[pi++];
            if (mat) {
                canvask_pt_t r1 = canvask_mat_transform_pt(mat, (canvask_pt_t){x1, y1, 0, 1}); x1 = r1.x; y1 = r1.y;
                canvask_pt_t r2 = canvask_mat_transform_pt(mat, (canvask_pt_t){x2, y2, 0, 1}); x2 = r2.x; y2 = r2.y;
            }
            if (canvask_path_quad_to(dst, x1, y1, x2, y2) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        } else if (c == CMD_CUBIC) {
            double x1 = src->pts[pi++], y1 = src->pts[pi++];
            double x2 = src->pts[pi++], y2 = src->pts[pi++];
            double x3 = src->pts[pi++], y3 = src->pts[pi++];
            if (mat) {
                canvask_pt_t r1 = canvask_mat_transform_pt(mat, (canvask_pt_t){x1, y1, 0, 1}); x1 = r1.x; y1 = r1.y;
                canvask_pt_t r2 = canvask_mat_transform_pt(mat, (canvask_pt_t){x2, y2, 0, 1}); x2 = r2.x; y2 = r2.y;
                canvask_pt_t r3 = canvask_mat_transform_pt(mat, (canvask_pt_t){x3, y3, 0, 1}); x3 = r3.x; y3 = r3.y;
            }
            if (canvask_path_bezier_to(dst, x1, y1, x2, y2, x3, y3) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        } else if (c == CMD_CLOSE) {
            if (canvask_path_close(dst) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        }
    }
    return CANVASK_OK;
}

typedef struct {
    double x0, y0, x1, y1;
    int dir;
} Edge;

typedef struct {
    Edge* data;
    size_t len;
    size_t cap;
} EdgeList;

static int edge_push(EdgeList* el, double x0, double y0, double x1, double y1)
{
    if (fabs(y1 - y0) < 1e-9) return 0;
    if (el->len >= el->cap) {
        size_t nc = (el->cap < 64u) ? 128u : (el->cap * 2u);
        if (nc > SIZE_MAX / sizeof(Edge)) return -1;
        Edge* p = (Edge*)realloc(el->data, nc * sizeof(Edge));
        if (!p) return -1;
        el->data = p;
        el->cap = nc;
    }
    Edge* e = &el->data[el->len++];
    if (y0 < y1) {
        e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1; e->dir = 1;
    } else {
        e->x0 = x1; e->y0 = y1; e->x1 = x0; e->y1 = y0; e->dir = -1;
    }
    return 0;
}

static void flatten_quad(EdgeList* el, double x0, double y0, double x1, double y1, double x2, double y2, int depth)
{
    double mx = (x0 + 2.0 * x1 + x2) * 0.25 - (x0 + x2) * 0.5;
    double my = (y0 + 2.0 * y1 + y2) * 0.25 - (y0 + y2) * 0.5;
    if (depth >= 8 || (mx * mx + my * my) <= 0.0625) {
        edge_push(el, x0, y0, x2, y2);
        return;
    }
    double x01 = (x0 + x1) * 0.5, y01 = (y0 + y1) * 0.5;
    double x12 = (x1 + x2) * 0.5, y12 = (y1 + y2) * 0.5;
    double x012 = (x01 + x12) * 0.5, y012 = (y01 + y12) * 0.5;
    flatten_quad(el, x0, y0, x01, y01, x012, y012, depth + 1);
    flatten_quad(el, x012, y012, x12, y12, x2, y2, depth + 1);
}

static void flatten_cubic(EdgeList* el, double x0, double y0, double x1, double y1,
                          double x2, double y2, double x3, double y3, int depth)
{
    double d1 = fabs((x1 - x3) * (y0 - y3) - (y1 - y3) * (x0 - x3));
    double d2 = fabs((x2 - x3) * (y0 - y3) - (y2 - y3) * (x0 - x3));
    double dx = x3 - x0, dy = y3 - y0;
    double len2 = dx * dx + dy * dy;
    if (depth >= 8 || (d1 + d2) * (d1 + d2) <= 0.0625 * (len2 + 1e-6)) {
        edge_push(el, x0, y0, x3, y3);
        return;
    }
    double x01 = (x0 + x1) * 0.5, y01 = (y0 + y1) * 0.5;
    double x12 = (x1 + x2) * 0.5, y12 = (y1 + y2) * 0.5;
    double x23 = (x2 + x3) * 0.5, y23 = (y2 + y3) * 0.5;
    double x012 = (x01 + x12) * 0.5, y012 = (y01 + y12) * 0.5;
    double x123 = (x12 + x23) * 0.5, y123 = (y12 + y23) * 0.5;
    double x0123 = (x012 + x123) * 0.5, y0123 = (y012 + y123) * 0.5;
    flatten_cubic(el, x0, y0, x01, y01, x012, y012, x0123, y0123, depth + 1);
    flatten_cubic(el, x0123, y0123, x123, y123, x23, y23, x3, y3, depth + 1);
}

static void path_to_edges(const canvask_path_t* path, const canvask_mat_t* ctm, EdgeList* el)
{
    double cx = 0, cy = 0, sx = 0, sy = 0;
    int open = 0;
    size_t pi = 0;
    for (size_t i = 0; i < path->ncmds; i++) {
        uint8_t c = path->cmds[i];
        if (c == CMD_MOVE) {
            if (open) edge_push(el, cx, cy, sx, sy);
            double x = path->pts[pi++], y = path->pts[pi++];
            if (ctm) { canvask_pt_t r = canvask_mat_transform_pt(ctm, (canvask_pt_t){x, y, 0, 1}); x = r.x; y = r.y; }
            cx = sx = x; cy = sy = y; open = 1;
        } else if (c == CMD_LINE) {
            double x = path->pts[pi++], y = path->pts[pi++];
            if (ctm) { canvask_pt_t r = canvask_mat_transform_pt(ctm, (canvask_pt_t){x, y, 0, 1}); x = r.x; y = r.y; }
            edge_push(el, cx, cy, x, y);
            cx = x; cy = y;
        } else if (c == CMD_QUAD) {
            double x1 = path->pts[pi++], y1 = path->pts[pi++];
            double x2 = path->pts[pi++], y2 = path->pts[pi++];
            if (ctm) {
                canvask_pt_t r1 = canvask_mat_transform_pt(ctm, (canvask_pt_t){x1, y1, 0, 1}); x1 = r1.x; y1 = r1.y;
                canvask_pt_t r2 = canvask_mat_transform_pt(ctm, (canvask_pt_t){x2, y2, 0, 1}); x2 = r2.x; y2 = r2.y;
            }
            flatten_quad(el, cx, cy, x1, y1, x2, y2, 0);
            cx = x2; cy = y2;
        } else if (c == CMD_CUBIC) {
            double x1 = path->pts[pi++], y1 = path->pts[pi++];
            double x2 = path->pts[pi++], y2 = path->pts[pi++];
            double x3 = path->pts[pi++], y3 = path->pts[pi++];
            if (ctm) {
                canvask_pt_t r1 = canvask_mat_transform_pt(ctm, (canvask_pt_t){x1, y1, 0, 1}); x1 = r1.x; y1 = r1.y;
                canvask_pt_t r2 = canvask_mat_transform_pt(ctm, (canvask_pt_t){x2, y2, 0, 1}); x2 = r2.x; y2 = r2.y;
                canvask_pt_t r3 = canvask_mat_transform_pt(ctm, (canvask_pt_t){x3, y3, 0, 1}); x3 = r3.x; y3 = r3.y;
            }
            flatten_cubic(el, cx, cy, x1, y1, x2, y2, x3, y3, 0);
            cx = x3; cy = y3;
        } else if (c == CMD_CLOSE) {
            if (open) edge_push(el, cx, cy, sx, sy);
            cx = sx; cy = sy; open = 0;
        }
    }
    if (open) edge_push(el, cx, cy, sx, sy);
}

int canvask_path_hit_fill(const canvask_path_t* p, const canvask_mat_t* ctm,
                          double x, double y, canvask_fill_rule_t rule)
{
    if (!p || p->ncmds == 0) return 0;
    EdgeList el = { 0 };
    path_to_edges(p, ctm, &el);
    int winding = 0;
    for (size_t i = 0; i < el.len; i++) {
        const Edge* e = &el.data[i];
        if (y >= e->y0 && y < e->y1) {
            double ix = e->x0 + (y - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
            if (ix > x) winding += e->dir;
        }
    }
    free(el.data);
    return (rule == CANVASK_FILL_EVENODD) ? ((winding & 1) != 0) : (winding != 0);
}

static void add_thick_seg(canvask_path_t* out, double x0, double y0, double x1, double y1,
                          double hw, canvask_cap_t cap, int is_start, int is_end)
{
    double dx = x1 - x0, dy = y1 - y0;
    double len = hypot(dx, dy);
    if (len < 1e-9) return;
    double nx = -dy / len * hw, ny = dx / len * hw;
    double ux = dx / len * hw, uy = dy / len * hw;
    double sx0 = x0, sy0 = y0, sx1 = x1, sy1 = y1;
    if (cap == CANVASK_CAP_SQUARE) {
        if (is_start) { sx0 -= ux; sy0 -= uy; }
        if (is_end)   { sx1 += ux; sy1 += uy; }
    }
    canvask_path_move_to(out, sx0 + nx, sy0 + ny);
    canvask_path_line_to(out, sx1 + nx, sy1 + ny);
    canvask_path_line_to(out, sx1 - nx, sy1 - ny);
    canvask_path_line_to(out, sx0 - nx, sy0 - ny);
    canvask_path_close(out);
    if (cap == CANVASK_CAP_ROUND) {
        if (is_start) canvask_path_arc(out, x0, y0, hw, 0.0, 2.0 * M_PI, 0);
        if (is_end)   canvask_path_arc(out, x1, y1, hw, 0.0, 2.0 * M_PI, 0);
    }
}

typedef struct {
    double* x;
    double* y;
    size_t len;
    size_t cap;
    int closed;
} PolySub;

static void polysub_push(PolySub* ps, double px, double py)
{
    if (ps->len >= ps->cap) {
        size_t nc = (ps->cap < 32u) ? 64u : (ps->cap * 2u);
        if (nc > SIZE_MAX / sizeof(double)) return;
        size_t bytes = nc * sizeof(double);
        double* nx = (double*)realloc(ps->x, bytes);
        double* ny = (double*)realloc(ps->y, bytes);
        if (!nx || !ny) {
            if (nx) ps->x = nx;
            if (ny) ps->y = ny;
            return;
        }
        ps->x = nx; ps->y = ny; ps->cap = nc;
    }
    ps->x[ps->len] = px;
    ps->y[ps->len] = py;
    ps->len++;
}

static void stroke_subpath(const PolySub* ps, const canvask_state_t* st, canvask_path_t* out)
{
    if (ps->len < 2u) return;
    double hw = st->line_width * 0.5;
    if (hw <= 0.0) return;

    if (st->ndash == 0u) {
        size_t nseg = ps->closed ? ps->len : (ps->len - 1u);
        for (size_t i = 0; i < nseg; i++) {
            size_t j = (i + 1u) % ps->len;
            add_thick_seg(out, ps->x[i], ps->y[i], ps->x[j], ps->y[j], hw, st->line_cap,
                          (!ps->closed && i == 0), (!ps->closed && i + 1u == nseg));
            if (st->line_join == CANVASK_JOIN_ROUND && (ps->closed || i + 1u < nseg))
                canvask_path_arc(out, ps->x[j], ps->y[j], hw, 0.0, 2.0 * M_PI, 0);
        }
        return;
    }

    double dash_period = 0.0;
    for (size_t k = 0; k < st->ndash; k++) dash_period += st->dash[k];
    if (dash_period <= 1e-9) return;
    double off = fmod(st->dash_offset, dash_period);
    if (off < 0.0) off += dash_period;
    size_t di = 0;
    while (off >= st->dash[di] && di + 1u < st->ndash) { off -= st->dash[di]; di++; }
    double drem = st->dash[di] - off;
    int draw = ((di & 1u) == 0u);

    size_t nseg = ps->closed ? ps->len : (ps->len - 1u);
    for (size_t i = 0; i < nseg; i++) {
        size_t j = (i + 1u) % ps->len;
        double x0 = ps->x[i], y0 = ps->y[i], x1 = ps->x[j], y1 = ps->y[j];
        double seg_len = hypot(x1 - x0, y1 - y0);
        double pos = 0.0;
        while (pos < seg_len - 1e-9) {
            double step = (drem < seg_len - pos) ? drem : (seg_len - pos);
            double t0 = pos / seg_len, t1 = (pos + step) / seg_len;
            if (draw) {
                add_thick_seg(out,
                    x0 + (x1 - x0) * t0, y0 + (y1 - y0) * t0,
                    x0 + (x1 - x0) * t1, y0 + (y1 - y0) * t1,
                    hw, st->line_cap, 1, 1);
            }
            pos += step;
            drem -= step;
            if (drem <= 1e-9) {
                di = (di + 1u) % st->ndash;
                drem = st->dash[di];
                draw = ((di & 1u) == 0u);
            }
        }
    }
}

static void expand_stroke_path(const canvask_path_t* path, const canvask_state_t* st, canvask_path_t* out)
{
    canvask_path_init(out);
    PolySub ps = { 0 };
    size_t pi = 0;
    for (size_t i = 0; i < path->ncmds; i++) {
        uint8_t c = path->cmds[i];
        if (c == CMD_MOVE) {
            if (ps.len >= 2u) stroke_subpath(&ps, st, out);
            ps.len = 0; ps.closed = 0;
            double x = path->pts[pi++], y = path->pts[pi++];
            polysub_push(&ps, x, y);
        } else if (c == CMD_LINE) {
            double x = path->pts[pi++], y = path->pts[pi++];
            polysub_push(&ps, x, y);
        } else if (c == CMD_QUAD) {
            double x0 = ps.len ? ps.x[ps.len - 1u] : 0.0, y0 = ps.len ? ps.y[ps.len - 1u] : 0.0;
            double x1 = path->pts[pi++], y1 = path->pts[pi++];
            double x2 = path->pts[pi++], y2 = path->pts[pi++];
            for (int s = 1; s <= 12; s++) {
                double t = (double)s / 12.0, u = 1.0 - t;
                polysub_push(&ps, u*u*x0 + 2.0*u*t*x1 + t*t*x2, u*u*y0 + 2.0*u*t*y1 + t*t*y2);
            }
        } else if (c == CMD_CUBIC) {
            double x0 = ps.len ? ps.x[ps.len - 1u] : 0.0, y0 = ps.len ? ps.y[ps.len - 1u] : 0.0;
            double x1 = path->pts[pi++], y1 = path->pts[pi++];
            double x2 = path->pts[pi++], y2 = path->pts[pi++];
            double x3 = path->pts[pi++], y3 = path->pts[pi++];
            for (int s = 1; s <= 16; s++) {
                double t = (double)s / 16.0, u = 1.0 - t;
                polysub_push(&ps,
                    u*u*u*x0 + 3.0*u*u*t*x1 + 3.0*u*t*t*x2 + t*t*t*x3,
                    u*u*u*y0 + 3.0*u*u*t*y1 + 3.0*u*t*t*y2 + t*t*t*y3);
            }
        } else if (c == CMD_CLOSE) {
            ps.closed = 1;
            if (ps.len >= 2u) stroke_subpath(&ps, st, out);
            ps.len = 0; ps.closed = 0;
        }
    }
    if (ps.len >= 2u) stroke_subpath(&ps, st, out);
    free(ps.x);
    free(ps.y);
}

int canvask_path_hit_stroke(const canvask_path_t* p, const canvask_state_t* st, double x, double y)
{
    if (!p || !st || p->ncmds == 0) return 0;
    canvask_path_t stroked;
    expand_stroke_path(p, st, &stroked);
    int hit = canvask_path_hit_fill(&stroked, &st->ctm, x, y, CANVASK_FILL_NONZERO);
    canvask_path_free(&stroked);
    return hit;
}

static canvask_rgba_t eval_gradient_t(const canvask_grad_t* g, double t)
{
    canvask_rgba_t zero = { 0, 0, 0, 0 };
    if (!g || g->nstops == 0u) return zero;
    if (t <= g->stops[0].offset) return g->stops[0].color;
    if (t >= g->stops[g->nstops - 1u].offset) return g->stops[g->nstops - 1u].color;
    for (size_t i = 1; i < g->nstops; i++) {
        if (t <= g->stops[i].offset) {
            double d = g->stops[i].offset - g->stops[i - 1u].offset;
            double f = (d > 1e-9) ? ((t - g->stops[i - 1u].offset) / d) : 0.0;
            canvask_rgba_t c0 = g->stops[i - 1u].color, c1 = g->stops[i].color;
            canvask_rgba_t out;
            out.r = clamp_u8_d((double)c0.r + ((double)c1.r - (double)c0.r) * f);
            out.g = clamp_u8_d((double)c0.g + ((double)c1.g - (double)c0.g) * f);
            out.b = clamp_u8_d((double)c0.b + ((double)c1.b - (double)c0.b) * f);
            out.a = clamp_u8_d((double)c0.a + ((double)c1.a - (double)c0.a) * f);
            return out;
        }
    }
    return g->stops[g->nstops - 1u].color;
}

static void sample_paint_span(const canvask_paint_t* paint, const canvask_mat_t* inv_ctm,
                              uint32_t y, uint32_t x0, uint32_t count, double global_alpha,
                              uint8_t* out_premul)
{
    if (paint->kind == CANVASK_PAINT_COLOR) {
        double a = ((double)paint->color.a / 255.0) * global_alpha;
        uint8_t pr = clamp_u8_d((double)paint->color.r * a);
        uint8_t pg = clamp_u8_d((double)paint->color.g * a);
        uint8_t pb = clamp_u8_d((double)paint->color.b * a);
        uint8_t pa = clamp_u8_d(a * 255.0);
        for (uint32_t i = 0; i < count; i++) {
            out_premul[i * 4u] = pr;
            out_premul[i * 4u + 1u] = pg;
            out_premul[i * 4u + 2u] = pb;
            out_premul[i * 4u + 3u] = pa;
        }
        return;
    }
    if (paint->kind == CANVASK_PAINT_LINEAR_GRAD && paint->grad) {
        const canvask_grad_t* g = paint->grad;
        double dx = g->x1 - g->x0, dy = g->y1 - g->y0;
        double den = dx * dx + dy * dy;
        double inv_den = (den > 1e-12) ? (1.0 / den) : 0.0;
        for (uint32_t i = 0; i < count; i++) {
            canvask_pt_t pt = canvask_mat_transform_pt(inv_ctm, (canvask_pt_t){(double)(x0 + i) + 0.5, (double)y + 0.5, 0, 1});
            double t = ((pt.x - g->x0) * dx + (pt.y - g->y0) * dy) * inv_den;
            canvask_rgba_t c = eval_gradient_t(g, clamp01_d(t));
            double a = ((double)c.a / 255.0) * global_alpha;
            out_premul[i * 4u] = clamp_u8_d((double)c.r * a);
            out_premul[i * 4u + 1u] = clamp_u8_d((double)c.g * a);
            out_premul[i * 4u + 2u] = clamp_u8_d((double)c.b * a);
            out_premul[i * 4u + 3u] = clamp_u8_d(a * 255.0);
        }
        return;
    }
    if (paint->kind == CANVASK_PAINT_RADIAL_GRAD && paint->grad) {
        const canvask_grad_t* g = paint->grad;
        double cdx = g->x1 - g->x0, cdy = g->y1 - g->y0, dr = g->r1 - g->r0;
        double qa = cdx * cdx + cdy * cdy - dr * dr;
        for (uint32_t i = 0; i < count; i++) {
            canvask_pt_t pt = canvask_mat_transform_pt(inv_ctm, (canvask_pt_t){(double)(x0 + i) + 0.5, (double)y + 0.5, 0, 1});
            double px = pt.x - g->x0, py = pt.y - g->y0;
            double qb = -2.0 * (px * cdx + py * cdy + g->r0 * dr);
            double qc = px * px + py * py - g->r0 * g->r0;
            double t = 0.0;
            if (fabs(qa) < 1e-12) {
                t = (fabs(qb) > 1e-12) ? (-qc / qb) : 0.0;
            } else {
                double disc = qb * qb - 4.0 * qa * qc;
                if (disc < 0.0) {
                    out_premul[i * 4u] = 0; out_premul[i * 4u + 1u] = 0;
                    out_premul[i * 4u + 2u] = 0; out_premul[i * 4u + 3u] = 0;
                    continue;
                }
                double sq = sqrt(disc);
                double t1 = (-qb + sq) / (2.0 * qa);
                double t2 = (-qb - sq) / (2.0 * qa);
                t = (g->r0 + t1 * dr >= 0.0) ? t1 : t2;
            }
            canvask_rgba_t c = eval_gradient_t(g, clamp01_d(t));
            double a = ((double)c.a / 255.0) * global_alpha;
            out_premul[i * 4u] = clamp_u8_d((double)c.r * a);
            out_premul[i * 4u + 1u] = clamp_u8_d((double)c.g * a);
            out_premul[i * 4u + 2u] = clamp_u8_d((double)c.b * a);
            out_premul[i * 4u + 3u] = clamp_u8_d(a * 255.0);
        }
        return;
    }
    if (paint->kind == CANVASK_PAINT_CONIC_GRAD && paint->grad) {
        const canvask_grad_t* g = paint->grad;
        for (uint32_t i = 0; i < count; i++) {
            canvask_pt_t pt = canvask_mat_transform_pt(inv_ctm, (canvask_pt_t){(double)(x0 + i) + 0.5, (double)y + 0.5, 0, 1});
            double ang = atan2(pt.y - g->y0, pt.x - g->x0) - g->start_angle;
            double t = fmod(ang / (2.0 * M_PI), 1.0);
            if (t < 0.0) t += 1.0;
            canvask_rgba_t c = eval_gradient_t(g, t);
            double a = ((double)c.a / 255.0) * global_alpha;
            out_premul[i * 4u] = clamp_u8_d((double)c.r * a);
            out_premul[i * 4u + 1u] = clamp_u8_d((double)c.g * a);
            out_premul[i * 4u + 2u] = clamp_u8_d((double)c.b * a);
            out_premul[i * 4u + 3u] = clamp_u8_d(a * 255.0);
        }
        return;
    }
    if (paint->kind == CANVASK_PAINT_PATTERN && paint->pat && paint->pat->rgba && paint->pat->width > 0 && paint->pat->height > 0) {
        const canvask_pattern_t* pat = paint->pat;
        canvask_mat_t inv_pat, full;
        canvask_mat_identity(&inv_pat);
        canvask_mat_invert(&pat->transform, &inv_pat);
        canvask_mat_mul(&inv_pat, inv_ctm, &full);
        int pw = (int)pat->width, ph = (int)pat->height;
        int rep_x = (pat->repeat == CANVASK_REPEAT_BOTH || pat->repeat == CANVASK_REPEAT_X);
        int rep_y = (pat->repeat == CANVASK_REPEAT_BOTH || pat->repeat == CANVASK_REPEAT_Y);
        canvask_pt_t p0 = canvask_mat_transform_pt(&full, (canvask_pt_t){(double)x0 + 0.5, (double)y + 0.5, 0, 1});
        double dx = full.m[0], dy = full.m[1];
        double cur_x = p0.x, cur_y = p0.y;
        if (rep_x && rep_y) {
            for (uint32_t i = 0; i < count; i++, cur_x += dx, cur_y += dy) {
                int px = (int)floor(cur_x) % pw; if (px < 0) px += pw;
                int py = (int)floor(cur_y) % ph; if (py < 0) py += ph;
                const uint8_t* sp = pat->rgba + ((size_t)py * pat->width + (size_t)px) * 4u;
                out_premul[i * 4u] = clamp_u8_d((double)sp[0] * global_alpha);
                out_premul[i * 4u + 1u] = clamp_u8_d((double)sp[1] * global_alpha);
                out_premul[i * 4u + 2u] = clamp_u8_d((double)sp[2] * global_alpha);
                out_premul[i * 4u + 3u] = clamp_u8_d((double)sp[3] * global_alpha);
            }
        } else if (rep_x) {
            for (uint32_t i = 0; i < count; i++, cur_x += dx, cur_y += dy) {
                int py = (int)floor(cur_y);
                if (py < 0 || py >= ph) {
                    out_premul[i * 4u] = 0; out_premul[i * 4u + 1u] = 0;
                    out_premul[i * 4u + 2u] = 0; out_premul[i * 4u + 3u] = 0;
                } else {
                    int px = (int)floor(cur_x) % pw; if (px < 0) px += pw;
                    const uint8_t* sp = pat->rgba + ((size_t)py * pat->width + (size_t)px) * 4u;
                    out_premul[i * 4u] = clamp_u8_d((double)sp[0] * global_alpha);
                    out_premul[i * 4u + 1u] = clamp_u8_d((double)sp[1] * global_alpha);
                    out_premul[i * 4u + 2u] = clamp_u8_d((double)sp[2] * global_alpha);
                    out_premul[i * 4u + 3u] = clamp_u8_d((double)sp[3] * global_alpha);
                }
            }
        } else if (rep_y) {
            for (uint32_t i = 0; i < count; i++, cur_x += dx, cur_y += dy) {
                int px = (int)floor(cur_x);
                if (px < 0 || px >= pw) {
                    out_premul[i * 4u] = 0; out_premul[i * 4u + 1u] = 0;
                    out_premul[i * 4u + 2u] = 0; out_premul[i * 4u + 3u] = 0;
                } else {
                    int py = (int)floor(cur_y) % ph; if (py < 0) py += ph;
                    const uint8_t* sp = pat->rgba + ((size_t)py * pat->width + (size_t)px) * 4u;
                    out_premul[i * 4u] = clamp_u8_d((double)sp[0] * global_alpha);
                    out_premul[i * 4u + 1u] = clamp_u8_d((double)sp[1] * global_alpha);
                    out_premul[i * 4u + 2u] = clamp_u8_d((double)sp[2] * global_alpha);
                    out_premul[i * 4u + 3u] = clamp_u8_d((double)sp[3] * global_alpha);
                }
            }
        } else {
            for (uint32_t i = 0; i < count; i++, cur_x += dx, cur_y += dy) {
                int px = (int)floor(cur_x), py = (int)floor(cur_y);
                if (px < 0 || px >= pw || py < 0 || py >= ph) {
                    out_premul[i * 4u] = 0; out_premul[i * 4u + 1u] = 0;
                    out_premul[i * 4u + 2u] = 0; out_premul[i * 4u + 3u] = 0;
                } else {
                    const uint8_t* sp = pat->rgba + ((size_t)py * pat->width + (size_t)px) * 4u;
                    out_premul[i * 4u] = clamp_u8_d((double)sp[0] * global_alpha);
                    out_premul[i * 4u + 1u] = clamp_u8_d((double)sp[1] * global_alpha);
                    out_premul[i * 4u + 2u] = clamp_u8_d((double)sp[2] * global_alpha);
                    out_premul[i * 4u + 3u] = clamp_u8_d((double)sp[3] * global_alpha);
                }
            }
        }
        return;
    }
    memset(out_premul, 0, (size_t)count * 4u);
}

static double lum_fn(double r, double g, double b) { return 0.3 * r + 0.59 * g + 0.11 * b; }
static double sat_fn(double r, double g, double b)
{
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    return mx - mn;
}
static void clip_color(double* r, double* g, double* b)
{
    double l = lum_fn(*r, *g, *b);
    double n = *r < *g ? (*r < *b ? *r : *b) : (*g < *b ? *g : *b);
    double x = *r > *g ? (*r > *b ? *r : *b) : (*g > *b ? *g : *b);
    if (n < 0.0 && l > n) {
        *r = l + ((*r - l) * l) / (l - n);
        *g = l + ((*g - l) * l) / (l - n);
        *b = l + ((*b - l) * l) / (l - n);
    }
    if (x > 1.0 && x > l) {
        *r = l + ((*r - l) * (1.0 - l)) / (x - l);
        *g = l + ((*g - l) * (1.0 - l)) / (x - l);
        *b = l + ((*b - l) * (1.0 - l)) / (x - l);
    }
}
static void set_lum(double* r, double* g, double* b, double l)
{
    double d = l - lum_fn(*r, *g, *b);
    *r += d; *g += d; *b += d;
    clip_color(r, g, b);
}
static void set_sat(double* r, double* g, double* b, double s)
{
    double* c[3] = { r, g, b };
    if (*c[0] > *c[1]) { double* t = c[0]; c[0] = c[1]; c[1] = t; }
    if (*c[1] > *c[2]) { double* t = c[1]; c[1] = c[2]; c[2] = t; }
    if (*c[0] > *c[1]) { double* t = c[0]; c[0] = c[1]; c[1] = t; }
    if (*c[2] > *c[0]) {
        *c[1] = ((*c[1] - *c[0]) * s) / (*c[2] - *c[0]);
        *c[2] = s;
    } else {
        *c[1] = 0.0; *c[2] = 0.0;
    }
    *c[0] = 0.0;
}

static double blend_channel(canvask_comp_t op, double cb, double cs)
{
    switch (op) {
    case CANVASK_COMP_MULTIPLY:    return cb * cs;
    case CANVASK_COMP_SCREEN:      return cb + cs - cb * cs;
    case CANVASK_COMP_OVERLAY:     return cb <= 0.5 ? (2.0 * cb * cs) : (1.0 - 2.0 * (1.0 - cb) * (1.0 - cs));
    case CANVASK_COMP_DARKEN:      return cb < cs ? cb : cs;
    case CANVASK_COMP_LIGHTEN:     return cb > cs ? cb : cs;
    case CANVASK_COMP_COLOR_DODGE: return (cb == 0.0) ? 0.0 : ((cs >= 1.0) ? 1.0 : clamp01_d(cb / (1.0 - cs)));
    case CANVASK_COMP_COLOR_BURN:  return (cb >= 1.0) ? 1.0 : ((cs <= 0.0) ? 0.0 : (1.0 - clamp01_d((1.0 - cb) / cs)));
    case CANVASK_COMP_HARD_LIGHT:  return cs <= 0.5 ? (2.0 * cb * cs) : (1.0 - 2.0 * (1.0 - cb) * (1.0 - cs));
    case CANVASK_COMP_SOFT_LIGHT: {
        if (cs <= 0.5) return cb - (1.0 - 2.0 * cs) * cb * (1.0 - cb);
        double d = (cb <= 0.25) ? (((16.0 * cb - 12.0) * cb + 4.0) * cb) : sqrt(cb);
        return cb + (2.0 * cs - 1.0) * (d - cb);
    }
    case CANVASK_COMP_DIFFERENCE:  return fabs(cb - cs);
    case CANVASK_COMP_EXCLUSION:   return cb + cs - 2.0 * cb * cs;
    case CANVASK_COMP_SOURCE_OVER:
    case CANVASK_COMP_SOURCE_IN:
    case CANVASK_COMP_SOURCE_OUT:
    case CANVASK_COMP_SOURCE_ATOP:
    case CANVASK_COMP_DEST_OVER:
    case CANVASK_COMP_DEST_IN:
    case CANVASK_COMP_DEST_OUT:
    case CANVASK_COMP_DEST_ATOP:
    case CANVASK_COMP_LIGHTER:
    case CANVASK_COMP_COPY:
    case CANVASK_COMP_XOR:
    case CANVASK_COMP_HUE:
    case CANVASK_COMP_SATURATION:
    case CANVASK_COMP_COLOR:
    case CANVASK_COMP_LUMINOSITY:
        return cs;
    }
    return cs;
}

static void composite_span(canvask_comp_t op, uint8_t* dst, const uint8_t* src,
                           const uint8_t* cov, uint32_t count)
{
    switch (op) {
    case CANVASK_COMP_SOURCE_OVER:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            uint32_t sa = (src[3] * cv + 127u) / 255u;
            uint32_t sr = (src[0] * cv + 127u) / 255u;
            uint32_t sg = (src[1] * cv + 127u) / 255u;
            uint32_t sb = (src[2] * cv + 127u) / 255u;
            uint32_t isa = 255u - sa;
            dst[0] = (uint8_t)(sr + (dst[0] * isa + 127u) / 255u);
            dst[1] = (uint8_t)(sg + (dst[1] * isa + 127u) / 255u);
            dst[2] = (uint8_t)(sb + (dst[2] * isa + 127u) / 255u);
            dst[3] = (uint8_t)(sa + (dst[3] * isa + 127u) / 255u);
        }
        break;
    case CANVASK_COMP_COPY:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            dst[0] = (uint8_t)((src[0] * cv + 127u) / 255u);
            dst[1] = (uint8_t)((src[1] * cv + 127u) / 255u);
            dst[2] = (uint8_t)((src[2] * cv + 127u) / 255u);
            dst[3] = (uint8_t)((src[3] * cv + 127u) / 255u);
        }
        break;
    case CANVASK_COMP_LIGHTER:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            uint32_t r = dst[0] + (src[0] * cv + 127u) / 255u;
            uint32_t g = dst[1] + (src[1] * cv + 127u) / 255u;
            uint32_t b = dst[2] + (src[2] * cv + 127u) / 255u;
            uint32_t a = dst[3] + (src[3] * cv + 127u) / 255u;
            dst[0] = (uint8_t)(r > 255u ? 255u : r);
            dst[1] = (uint8_t)(g > 255u ? 255u : g);
            dst[2] = (uint8_t)(b > 255u ? 255u : b);
            dst[3] = (uint8_t)(a > 255u ? 255u : a);
        }
        break;
    case CANVASK_COMP_SOURCE_IN:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double da = dst[3] / 255.0, f = cv / 255.0;
            dst[0] = clamp_u8_d(src[0] * f * da);
            dst[1] = clamp_u8_d(src[1] * f * da);
            dst[2] = clamp_u8_d(src[2] * f * da);
            dst[3] = clamp_u8_d(src[3] * f * da);
        }
        break;
    case CANVASK_COMP_SOURCE_OUT:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double ida = 1.0 - dst[3] / 255.0, f = cv / 255.0;
            dst[0] = clamp_u8_d(src[0] * f * ida);
            dst[1] = clamp_u8_d(src[1] * f * ida);
            dst[2] = clamp_u8_d(src[2] * f * ida);
            dst[3] = clamp_u8_d(src[3] * f * ida);
        }
        break;
    case CANVASK_COMP_SOURCE_ATOP:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            dst[0] = clamp_u8_d(src[0] * f * da + dst[0] * (1.0 - sa));
            dst[1] = clamp_u8_d(src[1] * f * da + dst[1] * (1.0 - sa));
            dst[2] = clamp_u8_d(src[2] * f * da + dst[2] * (1.0 - sa));
            dst[3] = clamp_u8_d((sa * da + da * (1.0 - sa)) * 255.0);
        }
        break;
    case CANVASK_COMP_DEST_OVER:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, ida = 1.0 - dst[3] / 255.0;
            dst[0] = clamp_u8_d(dst[0] + src[0] * f * ida);
            dst[1] = clamp_u8_d(dst[1] + src[1] * f * ida);
            dst[2] = clamp_u8_d(dst[2] + src[2] * f * ida);
            dst[3] = clamp_u8_d(dst[3] + src[3] * f * ida);
        }
        break;
    case CANVASK_COMP_DEST_IN:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            double sa = (src[3] / 255.0) * (cov[i] / 255.0);
            dst[0] = clamp_u8_d(dst[0] * sa);
            dst[1] = clamp_u8_d(dst[1] * sa);
            dst[2] = clamp_u8_d(dst[2] * sa);
            dst[3] = clamp_u8_d(dst[3] * sa);
        }
        break;
    case CANVASK_COMP_DEST_OUT:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            double isa = 1.0 - (src[3] / 255.0) * (cov[i] / 255.0);
            dst[0] = clamp_u8_d(dst[0] * isa);
            dst[1] = clamp_u8_d(dst[1] * isa);
            dst[2] = clamp_u8_d(dst[2] * isa);
            dst[3] = clamp_u8_d(dst[3] * isa);
        }
        break;
    case CANVASK_COMP_DEST_ATOP:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, ida = 1.0 - dst[3] / 255.0;
            dst[0] = clamp_u8_d(dst[0] * sa + src[0] * f * ida);
            dst[1] = clamp_u8_d(dst[1] * sa + src[1] * f * ida);
            dst[2] = clamp_u8_d(dst[2] * sa + src[2] * f * ida);
            dst[3] = clamp_u8_d(sa * 255.0);
        }
        break;
    case CANVASK_COMP_XOR:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            dst[0] = clamp_u8_d(src[0] * f * (1.0 - da) + dst[0] * (1.0 - sa));
            dst[1] = clamp_u8_d(src[1] * f * (1.0 - da) + dst[1] * (1.0 - sa));
            dst[2] = clamp_u8_d(src[2] * f * (1.0 - da) + dst[2] * (1.0 - sa));
            dst[3] = clamp_u8_d((sa * (1.0 - da) + da * (1.0 - sa)) * 255.0);
        }
        break;
    case CANVASK_COMP_MULTIPLY:
    case CANVASK_COMP_SCREEN:
    case CANVASK_COMP_OVERLAY:
    case CANVASK_COMP_DARKEN:
    case CANVASK_COMP_LIGHTEN:
    case CANVASK_COMP_COLOR_DODGE:
    case CANVASK_COMP_COLOR_BURN:
    case CANVASK_COMP_HARD_LIGHT:
    case CANVASK_COMP_SOFT_LIGHT:
    case CANVASK_COMP_DIFFERENCE:
    case CANVASK_COMP_EXCLUSION:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0;
            double sa = (src[3] / 255.0) * f;
            double da = dst[3] / 255.0;
            double sr = (sa > 1e-9) ? clamp01_d((src[0] * f / 255.0) / sa) : 0.0;
            double sg = (sa > 1e-9) ? clamp01_d((src[1] * f / 255.0) / sa) : 0.0;
            double sb = (sa > 1e-9) ? clamp01_d((src[2] * f / 255.0) / sa) : 0.0;
            double dr = (da > 1e-9) ? clamp01_d((dst[0] / 255.0) / da) : 0.0;
            double dg = (da > 1e-9) ? clamp01_d((dst[1] / 255.0) / da) : 0.0;
            double db = (da > 1e-9) ? clamp01_d((dst[2] / 255.0) / da) : 0.0;
            double br = blend_channel(op, dr, sr);
            double bg = blend_channel(op, dg, sg);
            double bb = blend_channel(op, db, sb);
            double oa = sa + da * (1.0 - sa);
            dst[0] = clamp_u8_d((sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) * 255.0);
            dst[1] = clamp_u8_d((sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) * 255.0);
            dst[2] = clamp_u8_d((sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) * 255.0);
            dst[3] = clamp_u8_d(oa * 255.0);
        }
        break;
    case CANVASK_COMP_HUE:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            double sr = (sa > 1e-9) ? clamp01_d((src[0] * f / 255.0) / sa) : 0.0;
            double sg = (sa > 1e-9) ? clamp01_d((src[1] * f / 255.0) / sa) : 0.0;
            double sb = (sa > 1e-9) ? clamp01_d((src[2] * f / 255.0) / sa) : 0.0;
            double dr = (da > 1e-9) ? clamp01_d((dst[0] / 255.0) / da) : 0.0;
            double dg = (da > 1e-9) ? clamp01_d((dst[1] / 255.0) / da) : 0.0;
            double db = (da > 1e-9) ? clamp01_d((dst[2] / 255.0) / da) : 0.0;
            double br = sr, bg = sg, bb = sb;
            set_sat(&br, &bg, &bb, sat_fn(dr, dg, db));
            set_lum(&br, &bg, &bb, lum_fn(dr, dg, db));
            double oa = sa + da * (1.0 - sa);
            dst[0] = clamp_u8_d((sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) * 255.0);
            dst[1] = clamp_u8_d((sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) * 255.0);
            dst[2] = clamp_u8_d((sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) * 255.0);
            dst[3] = clamp_u8_d(oa * 255.0);
        }
        break;
    case CANVASK_COMP_SATURATION:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            double sr = (sa > 1e-9) ? clamp01_d((src[0] * f / 255.0) / sa) : 0.0;
            double sg = (sa > 1e-9) ? clamp01_d((src[1] * f / 255.0) / sa) : 0.0;
            double sb = (sa > 1e-9) ? clamp01_d((src[2] * f / 255.0) / sa) : 0.0;
            double dr = (da > 1e-9) ? clamp01_d((dst[0] / 255.0) / da) : 0.0;
            double dg = (da > 1e-9) ? clamp01_d((dst[1] / 255.0) / da) : 0.0;
            double db = (da > 1e-9) ? clamp01_d((dst[2] / 255.0) / da) : 0.0;
            double br = dr, bg = dg, bb = db;
            set_sat(&br, &bg, &bb, sat_fn(sr, sg, sb));
            set_lum(&br, &bg, &bb, lum_fn(dr, dg, db));
            double oa = sa + da * (1.0 - sa);
            dst[0] = clamp_u8_d((sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) * 255.0);
            dst[1] = clamp_u8_d((sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) * 255.0);
            dst[2] = clamp_u8_d((sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) * 255.0);
            dst[3] = clamp_u8_d(oa * 255.0);
        }
        break;
    case CANVASK_COMP_COLOR:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            double sr = (sa > 1e-9) ? clamp01_d((src[0] * f / 255.0) / sa) : 0.0;
            double sg = (sa > 1e-9) ? clamp01_d((src[1] * f / 255.0) / sa) : 0.0;
            double sb = (sa > 1e-9) ? clamp01_d((src[2] * f / 255.0) / sa) : 0.0;
            double dr = (da > 1e-9) ? clamp01_d((dst[0] / 255.0) / da) : 0.0;
            double dg = (da > 1e-9) ? clamp01_d((dst[1] / 255.0) / da) : 0.0;
            double db = (da > 1e-9) ? clamp01_d((dst[2] / 255.0) / da) : 0.0;
            double br = sr, bg = sg, bb = sb;
            set_lum(&br, &bg, &bb, lum_fn(dr, dg, db));
            double oa = sa + da * (1.0 - sa);
            dst[0] = clamp_u8_d((sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) * 255.0);
            dst[1] = clamp_u8_d((sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) * 255.0);
            dst[2] = clamp_u8_d((sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) * 255.0);
            dst[3] = clamp_u8_d(oa * 255.0);
        }
        break;
    case CANVASK_COMP_LUMINOSITY:
        for (uint32_t i = 0; i < count; i++, dst += 4u, src += 4u) {
            uint32_t cv = cov[i];
            if (cv == 0u) continue;
            double f = cv / 255.0, sa = (src[3] / 255.0) * f, da = dst[3] / 255.0;
            double sr = (sa > 1e-9) ? clamp01_d((src[0] * f / 255.0) / sa) : 0.0;
            double sg = (sa > 1e-9) ? clamp01_d((src[1] * f / 255.0) / sa) : 0.0;
            double sb = (sa > 1e-9) ? clamp01_d((src[2] * f / 255.0) / sa) : 0.0;
            double dr = (da > 1e-9) ? clamp01_d((dst[0] / 255.0) / da) : 0.0;
            double dg = (da > 1e-9) ? clamp01_d((dst[1] / 255.0) / da) : 0.0;
            double db = (da > 1e-9) ? clamp01_d((dst[2] / 255.0) / da) : 0.0;
            double br = dr, bg = dg, bb = db;
            set_lum(&br, &bg, &bb, lum_fn(sr, sg, sb));
            double oa = sa + da * (1.0 - sa);
            dst[0] = clamp_u8_d((sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) * 255.0);
            dst[1] = clamp_u8_d((sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) * 255.0);
            dst[2] = clamp_u8_d((sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) * 255.0);
            dst[3] = clamp_u8_d(oa * 255.0);
        }
        break;
    }
}

typedef struct {
    double x;
    int dir;
} Cross;

static int cmp_cross(const void* a, const void* b)
{
    double da = ((const Cross*)a)->x, db = ((const Cross*)b)->x;
    return (da > db) - (da < db);
}

static void rasterize_edges_to_mask(const EdgeList* el, uint32_t w, uint32_t h,
                                    canvask_fill_rule_t rule, uint8_t* mask)
{
    memset(mask, 0, (size_t)w * h);
    if (el->len == 0u || w == 0u || h == 0u) return;

    double min_y = el->data[0].y0, max_y = el->data[0].y1;
    for (size_t i = 1; i < el->len; i++) {
        if (el->data[i].y0 < min_y) min_y = el->data[i].y0;
        if (el->data[i].y1 > max_y) max_y = el->data[i].y1;
    }
    int y0 = (int)floor(min_y); if (y0 < 0) y0 = 0;
    int y1 = (int)ceil(max_y);  if (y1 > (int)h) y1 = (int)h;
    if (y0 >= y1) return;

    Cross* xs = (Cross*)malloc((el->len + 2u) * sizeof(Cross));
    if (!xs) return;

    for (int y = y0; y < y1; y++) {
        uint8_t* row = mask + (size_t)y * w;
        for (int sub = 0; sub < 4; sub++) {
            double sy = (double)y + ((double)sub + 0.5) * 0.25;
            size_t nx = 0;
            for (size_t i = 0; i < el->len; i++) {
                const Edge* e = &el->data[i];
                if (sy >= e->y0 && sy < e->y1) {
                    xs[nx].x = e->x0 + (sy - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
                    xs[nx].dir = e->dir;
                    nx++;
                }
            }
            if (nx < 2u) continue;
            qsort(xs, nx, sizeof(Cross), cmp_cross);
            int wind = 0;
            for (size_t i = 0; i + 1u < nx; i++) {
                wind += xs[i].dir;
                int inside = (rule == CANVASK_FILL_EVENODD) ? ((wind & 1) != 0) : (wind != 0);
                if (!inside) continue;
                int x_a = (int)ceil(xs[i].x - 0.5);
                int x_b = (int)ceil(xs[i + 1u].x - 0.5);
                if (x_a < 0) x_a = 0;
                if (x_b > (int)w) x_b = (int)w;
                for (int x = x_a; x < x_b; x++) {
                    uint32_t v = (uint32_t)row[x] + 64u;
                    row[x] = (uint8_t)(v > 255u ? 255u : v);
                }
            }
        }
    }
    free(xs);
}

static void blur_alpha_mask(uint8_t* mask, uint32_t w, uint32_t h, double sigma)
{
    if (sigma <= 0.1 || w == 0u || h == 0u) return;
    int rad = (int)ceil(sigma * 3.0);
    if (rad > 64) rad = 64;
    int ksz = rad * 2 + 1;
    float kern[129];
    double sum = 0.0;
    for (int i = -rad; i <= rad; i++) {
        double v = exp(-((double)i * i) / (2.0 * sigma * sigma));
        kern[i + rad] = (float)v;
        sum += v;
    }
    for (int i = 0; i < ksz; i++) kern[i] /= (float)sum;

    float* tmp = NULL;
    if (ck_alloc_bytes((size_t)w * h, sizeof(float), 0, (void**)&tmp) != CANVASK_OK) return;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* srow = mask + (size_t)y * w;
        float* drow = tmp + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            float acc = 0.0f;
            for (int k = -rad; k <= rad; k++) {
                int sx = (int)x + k;
                if (sx < 0) sx = 0;
                if (sx >= (int)w) sx = (int)w - 1;
                acc += (float)srow[sx] * kern[k + rad];
            }
            drow[x] = acc;
        }
    }
    for (uint32_t y = 0; y < h; y++) {
        uint8_t* drow = mask + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            float acc = 0.0f;
            for (int k = -rad; k <= rad; k++) {
                int sy = (int)y + k;
                if (sy < 0) sy = 0;
                if (sy >= (int)h) sy = (int)h - 1;
                acc += tmp[(size_t)sy * w + x] * kern[k + rad];
            }
            drow[x] = clamp_u8_d((double)acc);
        }
    }
    free(tmp);
}

static void apply_filter_chain_rgba(uint8_t* rgba, uint32_t w, uint32_t h, const canvask_filter_chain_t* flt)
{
    if (!flt || flt->count == 0u || w == 0u || h == 0u) return;
    size_t npix = (size_t)w * h;
    for (size_t oi = 0; oi < flt->count; oi++) {
        const canvask_filter_op_t* op = &flt->ops[oi];
        if (op->kind == CANVASK_FLT_BRIGHTNESS) {
            double k = op->amount;
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                p[0] = clamp_u8_d((double)p[0] * k);
                p[1] = clamp_u8_d((double)p[1] * k);
                p[2] = clamp_u8_d((double)p[2] * k);
            }
        } else if (op->kind == CANVASK_FLT_OPACITY) {
            double k = clamp01_d(op->amount);
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                p[0] = clamp_u8_d((double)p[0] * k);
                p[1] = clamp_u8_d((double)p[1] * k);
                p[2] = clamp_u8_d((double)p[2] * k);
                p[3] = clamp_u8_d((double)p[3] * k);
            }
        } else if (op->kind == CANVASK_FLT_GRAYSCALE) {
            double amt = clamp01_d(op->amount);
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                double y = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
                p[0] = clamp_u8_d(p[0] + (y - p[0]) * amt);
                p[1] = clamp_u8_d(p[1] + (y - p[1]) * amt);
                p[2] = clamp_u8_d(p[2] + (y - p[2]) * amt);
            }
        } else if (op->kind == CANVASK_FLT_INVERT) {
            double amt = clamp01_d(op->amount);
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                double a = (double)p[3];
                p[0] = clamp_u8_d(p[0] + ((a - p[0]) - p[0]) * amt);
                p[1] = clamp_u8_d(p[1] + ((a - p[1]) - p[1]) * amt);
                p[2] = clamp_u8_d(p[2] + ((a - p[2]) - p[2]) * amt);
            }
        } else if (op->kind == CANVASK_FLT_SEPIA) {
            double amt = clamp01_d(op->amount);
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                double r = p[0], g = p[1], b = p[2];
                double sr = 0.393 * r + 0.769 * g + 0.189 * b;
                double sg = 0.349 * r + 0.686 * g + 0.168 * b;
                double sb = 0.272 * r + 0.534 * g + 0.131 * b;
                p[0] = clamp_u8_d(r + (sr - r) * amt);
                p[1] = clamp_u8_d(g + (sg - g) * amt);
                p[2] = clamp_u8_d(b + (sb - b) * amt);
            }
        } else if (op->kind == CANVASK_FLT_CONTRAST) {
            double k = op->amount;
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                double half = 0.5 * (double)p[3];
                p[0] = clamp_u8_d(((double)p[0] - half) * k + half);
                p[1] = clamp_u8_d(((double)p[1] - half) * k + half);
                p[2] = clamp_u8_d(((double)p[2] - half) * k + half);
            }
        } else if (op->kind == CANVASK_FLT_SATURATE) {
            double k = op->amount;
            for (size_t i = 0; i < npix; i++) {
                uint8_t* p = rgba + i * 4u;
                double y = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
                p[0] = clamp_u8_d(y + ((double)p[0] - y) * k);
                p[1] = clamp_u8_d(y + ((double)p[1] - y) * k);
                p[2] = clamp_u8_d(y + ((double)p[2] - y) * k);
            }
        } else if (op->kind == CANVASK_FLT_BLUR && op->amount > 0.1) {
            uint8_t* ch = NULL;
            if (ck_alloc_bytes(npix, 1u, 0, (void**)&ch) == CANVASK_OK) {
                for (int c = 0; c < 4; c++) {
                    for (size_t i = 0; i < npix; i++) ch[i] = rgba[i * 4u + (size_t)c];
                    blur_alpha_mask(ch, w, h, op->amount);
                    for (size_t i = 0; i < npix; i++) rgba[i * 4u + (size_t)c] = ch[i];
                }
                free(ch);
            }
        }
    }
}

static void state_init_defaults(canvask_state_t* st)
{
    memset(st, 0, sizeof(*st));
    st->line_width = 1.0;
    st->line_cap = CANVASK_CAP_BUTT;
    st->line_join = CANVASK_JOIN_MITER;
    st->miter_limit = 10.0;
    st->global_alpha = 1.0;
    st->comp = CANVASK_COMP_SOURCE_OVER;
    canvask_mat_identity(&st->ctm);
    st->smoothing = 1;
    st->smooth_quality = CANVASK_SMOOTH_LOW;
    canvask_font_default(&st->font);
    st->text_align = CANVASK_ALIGN_START;
    st->text_baseline = CANVASK_BASE_ALPHABETIC;
    st->direction = CANVASK_DIR_INHERIT;
}

int canvask_surface_init(canvask_surface_t* s, uint32_t w, uint32_t h, int has_alpha)
{
    if (!s) return CANVASK_ERR_INVAL;
    if (w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM || (uint64_t)w * h > CANVASK_MAX_PIXELS)
        return CANVASK_ERR_LIMIT;
    memset(s, 0, sizeof(*s));
    s->width = w;
    s->height = h;
    s->has_alpha = has_alpha ? 1 : 0;
    if (w > 0 && h > 0) {
        int rc = ck_alloc_bytes((size_t)w * h * 4u, 1u, 1, (void**)&s->rgba);
        if (rc != CANVASK_OK) return rc;
        if (!s->has_alpha) {
            for (size_t i = 3; i < (size_t)w * h * 4u; i += 4u) s->rgba[i] = 255;
        }
    }
    state_init_defaults(&s->state);
    canvask_path_init(&s->path);
    return CANVASK_OK;
}

void canvask_surface_free(canvask_surface_t* s)
{
    if (!s) return;
    free(s->rgba);
    free(s->state.clip_mask);
    for (size_t i = 0; i < s->stack_len; i++)
        free(s->stack[i].clip_mask);
    free(s->stack);
    canvask_path_free(&s->path);
    memset(s, 0, sizeof(*s));
}

void canvask_surface_reset(canvask_surface_t* s)
{
    if (!s) return;
    if (s->rgba && s->width > 0 && s->height > 0) {
        size_t bytes = (size_t)s->width * s->height * 4u;
        memset(s->rgba, 0, bytes);
        if (!s->has_alpha) {
            for (size_t i = 3; i < bytes; i += 4u) s->rgba[i] = 255;
        }
    }
    free(s->state.clip_mask);
    for (size_t i = 0; i < s->stack_len; i++)
        free(s->stack[i].clip_mask);
    s->stack_len = 0;
    state_init_defaults(&s->state);
    canvask_path_clear(&s->path);
}

int canvask_surface_resize(canvask_surface_t* s, uint32_t w, uint32_t h)
{
    if (!s) return CANVASK_ERR_INVAL;
    if (w > CANVASK_MAX_DIM || h > CANVASK_MAX_DIM || (uint64_t)w * h > CANVASK_MAX_PIXELS)
        return CANVASK_ERR_LIMIT;
    uint8_t* nbuf = NULL;
    if (w > 0 && h > 0) {
        int rc = ck_alloc_bytes((size_t)w * h * 4u, 1u, 1, (void**)&nbuf);
        if (rc != CANVASK_OK) return rc;
    }
    free(s->rgba);
    s->rgba = nbuf;
    s->width = w;
    s->height = h;
    canvask_surface_reset(s);
    return CANVASK_OK;
}

int canvask_surface_save(canvask_surface_t* s)
{
    if (!s) return CANVASK_ERR_INVAL;
    if (s->stack_len >= CANVASK_MAX_STACK) return CANVASK_ERR_LIMIT;
    if (s->stack_len >= s->stack_cap) {
        size_t nc = (s->stack_cap < 8u) ? 16u : (s->stack_cap * 2u);
        if (nc > CANVASK_MAX_STACK) nc = CANVASK_MAX_STACK;
        canvask_state_t* p = (canvask_state_t*)realloc(s->stack, nc * sizeof(canvask_state_t));
        if (!p) return CANVASK_ERR_NOMEM;
        s->stack = p;
        s->stack_cap = nc;
    }
    canvask_state_t copy = s->state;
    if (s->state.clip_mask && s->width > 0 && s->height > 0) {
        size_t sz = (size_t)s->width * s->height;
        uint8_t* cm = NULL;
        if (ck_alloc_bytes(sz, 1u, 0, (void**)&cm) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        memcpy(cm, s->state.clip_mask, sz);
        copy.clip_mask = cm;
    }
    s->stack[s->stack_len++] = copy;
    return CANVASK_OK;
}

int canvask_surface_restore(canvask_surface_t* s)
{
    if (!s || s->stack_len == 0u) return CANVASK_OK;
    free(s->state.clip_mask);
    s->state = s->stack[--s->stack_len];
    return CANVASK_OK;
}

static int blit_mask_with_paint(canvask_surface_t* s, uint8_t* mask, const canvask_paint_t* paint)
{
    uint32_t w = s->width, h = s->height;
    size_t npix = (size_t)w * h;
    if (s->state.clip_mask) {
        const uint8_t* cm = s->state.clip_mask;
        for (size_t i = 0; i < npix; i++)
            mask[i] = (uint8_t)(((uint32_t)mask[i] * cm[i] + 127u) / 255u);
    }

    if (s->state.shadow_color.a > 0 && (s->state.shadow_blur > 0.0 || s->state.shadow_ox != 0.0 || s->state.shadow_oy != 0.0)) {
        uint8_t* sh = NULL;
        if (ck_alloc_bytes(npix, 1u, 1, (void**)&sh) == CANVASK_OK) {
            int ox = (int)llround(s->state.shadow_ox);
            int oy = (int)llround(s->state.shadow_oy);
            for (uint32_t y = 0; y < h; y++) {
                int dy = (int)y + oy;
                if (dy < 0 || dy >= (int)h) continue;
                for (uint32_t x = 0; x < w; x++) {
                    int dx = (int)x + ox;
                    if (dx < 0 || dx >= (int)w) continue;
                    sh[(size_t)dy * w + (size_t)dx] = mask[(size_t)y * w + x];
                }
            }
            if (s->state.shadow_blur > 0.0)
                blur_alpha_mask(sh, w, h, s->state.shadow_blur * 0.5);
            if (s->state.clip_mask) {
                for (size_t i = 0; i < npix; i++)
                    sh[i] = (uint8_t)(((uint32_t)sh[i] * s->state.clip_mask[i] + 127u) / 255u);
            }
            uint8_t* row_src = NULL;
            if (ck_alloc_bytes((size_t)w * 4u, 1u, 0, (void**)&row_src) == CANVASK_OK) {
                canvask_paint_t sp;
                memset(&sp, 0, sizeof(sp));
                sp.kind = CANVASK_PAINT_COLOR;
                sp.color = s->state.shadow_color;
                canvask_mat_t id;
                canvask_mat_identity(&id);
                sample_paint_span(&sp, &id, 0, 0, w, s->state.global_alpha, row_src);
                for (uint32_t y = 0; y < h; y++)
                    composite_span(s->state.comp, s->rgba + (size_t)y * w * 4u, row_src, sh + (size_t)y * w, w);
                free(row_src);
            }
            free(sh);
        }
    }

    canvask_mat_t inv_ctm;
    if (canvask_mat_invert(&s->state.ctm, &inv_ctm) != CANVASK_OK)
        canvask_mat_identity(&inv_ctm);

    if (s->state.filter.count > 0u) {
        uint8_t* tmp = NULL;
        if (ck_alloc_bytes(npix * 4u, 1u, 1, (void**)&tmp) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        uint8_t* row_src = NULL;
        if (ck_alloc_bytes((size_t)w * 4u, 1u, 0, (void**)&row_src) != CANVASK_OK) { free(tmp); return CANVASK_ERR_NOMEM; }
        for (uint32_t y = 0; y < h; y++) {
            sample_paint_span(paint, &inv_ctm, y, 0, w, s->state.global_alpha, row_src);
            composite_span(CANVASK_COMP_SOURCE_OVER, tmp + (size_t)y * w * 4u, row_src, mask + (size_t)y * w, w);
        }
        apply_filter_chain_rgba(tmp, w, h, &s->state.filter);
        uint8_t* ones = NULL;
        if (ck_alloc_bytes(w, 1u, 0, (void**)&ones) == CANVASK_OK) {
            memset(ones, 255, w);
            for (uint32_t y = 0; y < h; y++)
                composite_span(s->state.comp, s->rgba + (size_t)y * w * 4u, tmp + (size_t)y * w * 4u, ones, w);
            free(ones);
        }
        free(row_src);
        free(tmp);
    } else {
        uint8_t* row_src = NULL;
        if (ck_alloc_bytes((size_t)w * 4u, 1u, 0, (void**)&row_src) != CANVASK_OK) return CANVASK_ERR_NOMEM;
        for (uint32_t y = 0; y < h; y++) {
            sample_paint_span(paint, &inv_ctm, y, 0, w, s->state.global_alpha, row_src);
            composite_span(s->state.comp, s->rgba + (size_t)y * w * 4u, row_src, mask + (size_t)y * w, w);
        }
        free(row_src);
    }

    if (!s->has_alpha) {
        for (size_t i = 3; i < npix * 4u; i += 4u) s->rgba[i] = 255;
    }
    return CANVASK_OK;
}

int canvask_fill_path(canvask_surface_t* s, const canvask_path_t* path,
                      const canvask_paint_t* paint, canvask_fill_rule_t rule)
{
    if (!s || !path || !paint) return CANVASK_ERR_INVAL;
    if (!s->rgba || s->width == 0u || s->height == 0u || path->ncmds == 0u) return CANVASK_OK;
    EdgeList el = { 0 };
    path_to_edges(path, &s->state.ctm, &el);
    if (el.len == 0u) { free(el.data); return CANVASK_OK; }
    uint8_t* mask = NULL;
    int rc = ck_alloc_bytes((size_t)s->width * s->height, 1u, 0, (void**)&mask);
    if (rc != CANVASK_OK) { free(el.data); return rc; }
    rasterize_edges_to_mask(&el, s->width, s->height, rule, mask);
    free(el.data);
    rc = blit_mask_with_paint(s, mask, paint);
    free(mask);
    return rc;
}

int canvask_stroke_path(canvask_surface_t* s, const canvask_path_t* path,
                        const canvask_paint_t* paint)
{
    if (!s || !path || !paint) return CANVASK_ERR_INVAL;
    if (!s->rgba || s->width == 0u || s->height == 0u || path->ncmds == 0u) return CANVASK_OK;
    canvask_path_t stroked;
    expand_stroke_path(path, &s->state, &stroked);
    int rc = canvask_fill_path(s, &stroked, paint, CANVASK_FILL_NONZERO);
    canvask_path_free(&stroked);
    return rc;
}

int canvask_clip_path(canvask_surface_t* s, const canvask_path_t* path, canvask_fill_rule_t rule)
{
    if (!s || !path) return CANVASK_ERR_INVAL;
    if (s->width == 0u || s->height == 0u) return CANVASK_OK;
    size_t npix = (size_t)s->width * s->height;
    uint8_t* mask = NULL;
    int rc = ck_alloc_bytes(npix, 1u, 0, (void**)&mask);
    if (rc != CANVASK_OK) return rc;
    EdgeList el = { 0 };
    path_to_edges(path, &s->state.ctm, &el);
    rasterize_edges_to_mask(&el, s->width, s->height, rule, mask);
    free(el.data);
    if (!s->state.clip_mask) {
        s->state.clip_mask = mask;
    } else {
        for (size_t i = 0; i < npix; i++)
            s->state.clip_mask[i] = (uint8_t)(((uint32_t)s->state.clip_mask[i] * mask[i] + 127u) / 255u);
        free(mask);
    }
    return CANVASK_OK;
}

int canvask_fill_rect(canvask_surface_t* s, double x, double y, double w, double h,
                      const canvask_paint_t* paint)
{
    if (!s || !paint || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return CANVASK_OK;
    if (w == 0.0 || h == 0.0 || !s->rgba || s->width == 0u || s->height == 0u) return CANVASK_OK;
    canvask_path_t p;
    canvask_path_init(&p);
    int rc = canvask_path_rect(&p, x, y, w, h);
    if (rc == CANVASK_OK) rc = canvask_fill_path(s, &p, paint, CANVASK_FILL_NONZERO);
    canvask_path_free(&p);
    return rc;
}

int canvask_stroke_rect(canvask_surface_t* s, double x, double y, double w, double h,
                        const canvask_paint_t* paint)
{
    if (!s || !paint || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return CANVASK_OK;
    if ((w == 0.0 && h == 0.0) || !s->rgba || s->width == 0u || s->height == 0u) return CANVASK_OK;
    canvask_path_t p;
    canvask_path_init(&p);
    int rc = canvask_path_rect(&p, x, y, w, h);
    if (rc == CANVASK_OK) rc = canvask_stroke_path(s, &p, paint);
    canvask_path_free(&p);
    return rc;
}

void canvask_clear_rect(canvask_surface_t* s, double x, double y, double w, double h)
{
    if (!s || !s->rgba || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return;
    if (w == 0.0 || h == 0.0 || s->width == 0u || s->height == 0u) return;
    canvask_state_t saved = s->state;
    s->state.comp = CANVASK_COMP_COPY;
    s->state.global_alpha = 1.0;
    s->state.shadow_color.a = 0;
    s->state.filter.count = 0;
    canvask_paint_t clear_p;
    memset(&clear_p, 0, sizeof(clear_p));
    clear_p.kind = CANVASK_PAINT_COLOR;
    clear_p.color.a = s->has_alpha ? 0 : 255;
    canvask_fill_rect(s, x, y, w, h, &clear_p);
    s->state.comp = saved.comp;
    s->state.global_alpha = saved.global_alpha;
    s->state.shadow_color = saved.shadow_color;
    s->state.filter = saved.filter;
}

void canvask_unpremul_surface(const canvask_surface_t* s, uint8_t* out_rgba)
{
    size_t npix = (size_t)s->width * s->height;
    const uint8_t* src = s->rgba;
    for (size_t i = 0; i < npix; i++) {
        uint8_t a = src[i * 4u + 3u];
        if (a == 0u) {
            out_rgba[i * 4u] = 0; out_rgba[i * 4u + 1u] = 0;
            out_rgba[i * 4u + 2u] = 0; out_rgba[i * 4u + 3u] = 0;
        } else if (a == 255u) {
            out_rgba[i * 4u] = src[i * 4u];
            out_rgba[i * 4u + 1u] = src[i * 4u + 1u];
            out_rgba[i * 4u + 2u] = src[i * 4u + 2u];
            out_rgba[i * 4u + 3u] = 255u;
        } else {
            uint32_t r = ((uint32_t)src[i * 4u] * 255u + a / 2u) / a;
            uint32_t g = ((uint32_t)src[i * 4u + 1u] * 255u + a / 2u) / a;
            uint32_t b = ((uint32_t)src[i * 4u + 2u] * 255u + a / 2u) / a;
            out_rgba[i * 4u] = (uint8_t)(r > 255u ? 255u : r);
            out_rgba[i * 4u + 1u] = (uint8_t)(g > 255u ? 255u : g);
            out_rgba[i * 4u + 2u] = (uint8_t)(b > 255u ? 255u : b);
            out_rgba[i * 4u + 3u] = a;
        }
    }
}

void canvask_premul_rgba(const uint8_t* src_rgba, uint8_t* dst_premul, size_t npix)
{
    for (size_t i = 0; i < npix; i++) {
        uint32_t a = src_rgba[i * 4u + 3u];
        dst_premul[i * 4u] = (uint8_t)(((uint32_t)src_rgba[i * 4u] * a + 127u) / 255u);
        dst_premul[i * 4u + 1u] = (uint8_t)(((uint32_t)src_rgba[i * 4u + 1u] * a + 127u) / 255u);
        dst_premul[i * 4u + 2u] = (uint8_t)(((uint32_t)src_rgba[i * 4u + 2u] * a + 127u) / 255u);
        dst_premul[i * 4u + 3u] = (uint8_t)a;
    }
}

int canvask_get_image_data(const canvask_surface_t* s, int32_t sx, int32_t sy,
                           uint32_t sw, uint32_t sh, uint8_t* out_unpremul_rgba)
{
    if (!s || !out_unpremul_rgba || sw == 0u || sh == 0u) return CANVASK_ERR_INVAL;
    memset(out_unpremul_rgba, 0, (size_t)sw * sh * 4u);
    if (!s->rgba || s->width == 0u || s->height == 0u) return CANVASK_OK;
    int64_t x0 = sx < 0 ? 0 : sx;
    int64_t y0 = sy < 0 ? 0 : sy;
    int64_t x1 = (int64_t)sx + (int64_t)sw;
    int64_t y1 = (int64_t)sy + (int64_t)sh;
    if (x1 > (int64_t)s->width) x1 = (int64_t)s->width;
    if (y1 > (int64_t)s->height) y1 = (int64_t)s->height;
    if (x0 >= x1 || y0 >= y1) return CANVASK_OK;
    for (int64_t y = y0; y < y1; y++) {
        const uint8_t* srow = s->rgba + ((size_t)y * s->width + (size_t)x0) * 4u;
        uint8_t* drow = out_unpremul_rgba + ((size_t)(y - sy) * sw + (size_t)(x0 - sx)) * 4u;
        size_t cnt = (size_t)(x1 - x0);
        for (size_t i = 0; i < cnt; i++) {
            uint8_t a = srow[i * 4u + 3u];
            if (a == 0u) {
                drow[i * 4u] = 0; drow[i * 4u + 1u] = 0; drow[i * 4u + 2u] = 0; drow[i * 4u + 3u] = 0;
            } else if (a == 255u) {
                drow[i * 4u] = srow[i * 4u]; drow[i * 4u + 1u] = srow[i * 4u + 1u];
                drow[i * 4u + 2u] = srow[i * 4u + 2u]; drow[i * 4u + 3u] = 255u;
            } else {
                uint32_t r = ((uint32_t)srow[i * 4u] * 255u + a / 2u) / a;
                uint32_t g = ((uint32_t)srow[i * 4u + 1u] * 255u + a / 2u) / a;
                uint32_t b = ((uint32_t)srow[i * 4u + 2u] * 255u + a / 2u) / a;
                drow[i * 4u] = (uint8_t)(r > 255u ? 255u : r);
                drow[i * 4u + 1u] = (uint8_t)(g > 255u ? 255u : g);
                drow[i * 4u + 2u] = (uint8_t)(b > 255u ? 255u : b);
                drow[i * 4u + 3u] = a;
            }
        }
    }
    return CANVASK_OK;
}

void canvask_put_image_data(canvask_surface_t* s, const uint8_t* unpremul_rgba,
                            uint32_t sw, uint32_t sh, int32_t dx, int32_t dy,
                            int32_t dirty_x, int32_t dirty_y, int32_t dirty_w, int32_t dirty_h)
{
    if (!s || !s->rgba || !unpremul_rgba || sw == 0u || sh == 0u) return;
    if (dirty_w < 0) { dirty_x += dirty_w; dirty_w = -dirty_w; }
    if (dirty_h < 0) { dirty_y += dirty_h; dirty_h = -dirty_h; }
    if (dirty_x < 0) { dirty_w += dirty_x; dirty_x = 0; }
    if (dirty_y < 0) { dirty_h += dirty_y; dirty_y = 0; }
    if (dirty_x + dirty_w > (int32_t)sw) dirty_w = (int32_t)sw - dirty_x;
    if (dirty_y + dirty_h > (int32_t)sh) dirty_h = (int32_t)sh - dirty_y;
    if (dirty_w <= 0 || dirty_h <= 0) return;

    int64_t x0 = (int64_t)dx + dirty_x;
    int64_t y0 = (int64_t)dy + dirty_y;
    int64_t x1 = x0 + dirty_w;
    int64_t y1 = y0 + dirty_h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)s->width) x1 = (int64_t)s->width;
    if (y1 > (int64_t)s->height) y1 = (int64_t)s->height;
    if (x0 >= x1 || y0 >= y1) return;

    for (int64_t y = y0; y < y1; y++) {
        const uint8_t* srow = unpremul_rgba + ((size_t)(y - dy) * sw + (size_t)(x0 - dx)) * 4u;
        uint8_t* drow = s->rgba + ((size_t)y * s->width + (size_t)x0) * 4u;
        size_t cnt = (size_t)(x1 - x0);
        if (s->has_alpha) {
            canvask_premul_rgba(srow, drow, cnt);
        } else {
            for (size_t i = 0; i < cnt; i++) {
                drow[i * 4u] = srow[i * 4u];
                drow[i * 4u + 1u] = srow[i * 4u + 1u];
                drow[i * 4u + 2u] = srow[i * 4u + 2u];
                drow[i * 4u + 3u] = 255u;
            }
        }
    }
}

int canvask_draw_image(canvask_surface_t* dst, const uint8_t* src_premul_rgba,
                       uint32_t src_w, uint32_t src_h,
                       double sx, double sy, double sw, double sh,
                       double dx, double dy, double dw, double dh)
{
    if (!dst || !dst->rgba || !src_premul_rgba || src_w == 0u || src_h == 0u) return CANVASK_OK;
    if (sw == 0.0 || sh == 0.0 || dw == 0.0 || dh == 0.0) return CANVASK_OK;
    canvask_mat_t inv_ctm;
    if (canvask_mat_invert(&dst->state.ctm, &inv_ctm) != CANVASK_OK) return CANVASK_OK;

    uint32_t w = dst->width, h = dst->height;
    uint8_t* row_src = NULL;
    uint8_t* row_cov = NULL;
    if (ck_alloc_bytes((size_t)w * 4u, 1u, 0, (void**)&row_src) != CANVASK_OK) return CANVASK_ERR_NOMEM;
    if (ck_alloc_bytes(w, 1u, 0, (void**)&row_cov) != CANVASK_OK) { free(row_src); return CANVASK_ERR_NOMEM; }

    double ga = dst->state.global_alpha;
    int smooth = dst->state.smoothing;
    double dx_min = dw >= 0 ? dx : dx + dw, dx_max = dw >= 0 ? dx + dw : dx;
    double dy_min = dh >= 0 ? dy : dy + dh, dy_max = dh >= 0 ? dy + dh : dy;

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* cm = dst->state.clip_mask ? (dst->state.clip_mask + (size_t)y * w) : NULL;
        if (!smooth) {
            for (uint32_t x = 0; x < w; x++) {
                canvask_pt_t pt = canvask_mat_transform_pt(&inv_ctm, (canvask_pt_t){(double)x + 0.5, (double)y + 0.5, 0, 1});
                if (pt.x < dx_min || pt.x >= dx_max || pt.y < dy_min || pt.y >= dy_max) {
                    row_cov[x] = 0;
                    continue;
                }
                double fx = sx + ((pt.x - dx) / dw) * sw;
                double fy = sy + ((pt.y - dy) / dh) * sh;
                if (fx < 0.0 || fy < 0.0 || fx >= (double)src_w || fy >= (double)src_h) {
                    row_cov[x] = 0;
                    continue;
                }
                uint32_t ix = (uint32_t)floor(fx), iy = (uint32_t)floor(fy);
                const uint8_t* sp = src_premul_rgba + ((size_t)iy * src_w + ix) * 4u;
                uint8_t* o = row_src + (size_t)x * 4u;
                o[0] = clamp_u8_d((double)sp[0] * ga);
                o[1] = clamp_u8_d((double)sp[1] * ga);
                o[2] = clamp_u8_d((double)sp[2] * ga);
                o[3] = clamp_u8_d((double)sp[3] * ga);
                row_cov[x] = 255u;
            }
        } else {
            for (uint32_t x = 0; x < w; x++) {
                canvask_pt_t pt = canvask_mat_transform_pt(&inv_ctm, (canvask_pt_t){(double)x + 0.5, (double)y + 0.5, 0, 1});
                if (pt.x < dx_min || pt.x >= dx_max || pt.y < dy_min || pt.y >= dy_max) {
                    row_cov[x] = 0;
                    continue;
                }
                double fx = sx + ((pt.x - dx) / dw) * sw;
                double fy = sy + ((pt.y - dy) / dh) * sh;
                if (fx < 0.0 || fy < 0.0 || fx >= (double)src_w || fy >= (double)src_h) {
                    row_cov[x] = 0;
                    continue;
                }
                double gx = fx - 0.5, gy = fy - 0.5;
                int x0 = (int)floor(gx), y0 = (int)floor(gy);
                double ax = gx - x0, ay = gy - y0;
                int x1 = x0 + 1, y1 = y0 + 1;
                if (x0 < 0)
                    x0 = 0;
                else if (x0 >= (int)src_w)
                    x0 = (int)src_w - 1;
                if (x1 < 0)
                    x1 = 0;
                else if (x1 >= (int)src_w)
                    x1 = (int)src_w - 1;
                if (y0 < 0)
                    y0 = 0;
                else if (y0 >= (int)src_h)
                    y0 = (int)src_h - 1;
                if (y1 < 0)
                    y1 = 0;
                else if (y1 >= (int)src_h)
                    y1 = (int)src_h - 1;
                const uint8_t* p00 = src_premul_rgba + ((size_t)y0 * src_w + (size_t)x0) * 4u;
                const uint8_t* p10 = src_premul_rgba + ((size_t)y0 * src_w + (size_t)x1) * 4u;
                const uint8_t* p01 = src_premul_rgba + ((size_t)y1 * src_w + (size_t)x0) * 4u;
                const uint8_t* p11 = src_premul_rgba + ((size_t)y1 * src_w + (size_t)x1) * 4u;
                double w00 = (1.0 - ax) * (1.0 - ay), w10 = ax * (1.0 - ay);
                double w01 = (1.0 - ax) * ay, w11 = ax * ay;
                uint8_t* o = row_src + (size_t)x * 4u;
                o[0] = clamp_u8_d((p00[0]*w00 + p10[0]*w10 + p01[0]*w01 + p11[0]*w11) * ga);
                o[1] = clamp_u8_d((p00[1]*w00 + p10[1]*w10 + p01[1]*w01 + p11[1]*w11) * ga);
                o[2] = clamp_u8_d((p00[2]*w00 + p10[2]*w10 + p01[2]*w01 + p11[2]*w11) * ga);
                o[3] = clamp_u8_d((p00[3]*w00 + p10[3]*w10 + p01[3]*w01 + p11[3]*w11) * ga);
                row_cov[x] = 255u;
            }
        }
        if (cm) {
            for (uint32_t x = 0; x < w; x++)
                row_cov[x] = (uint8_t)(((uint32_t)row_cov[x] * cm[x] + 127u) / 255u);
        }
        composite_span(dst->state.comp, dst->rgba + (size_t)y * w * 4u, row_src, row_cov, w);
    }
    if (!dst->has_alpha) {
        for (size_t i = 3; i < (size_t)w * h * 4u; i += 4u) dst->rgba[i] = 255;
    }
    free(row_cov);
    free(row_src);
    return CANVASK_OK;
}
