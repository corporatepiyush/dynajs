#include "../dyn-canvask.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void canvask_mat_identity(canvask_mat_t* m)
{
    memset(m->m, 0, sizeof(m->m));
    m->m[0] = 1.0;
    m->m[5] = 1.0;
    m->m[10] = 1.0;
    m->m[15] = 1.0;
    m->is_2d = 1;
}

void canvask_mat_from_2d(canvask_mat_t* m, double a, double b, double c, double d, double e, double f)
{
    canvask_mat_identity(m);
    m->m[0] = a;
    m->m[1] = b;
    m->m[4] = c;
    m->m[5] = d;
    m->m[12] = e;
    m->m[13] = f;
    m->is_2d = 1;
}

int canvask_mat_is_identity(const canvask_mat_t* m)
{
    static const double id[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    for (int i = 0; i < 16; i++) {
        if (m->m[i] != id[i]) return 0;
    }
    return 1;
}

void canvask_mat_mul(const canvask_mat_t* a, const canvask_mat_t* b, canvask_mat_t* out)
{
    canvask_mat_t r;
    if (a->is_2d && b->is_2d) {
        canvask_mat_identity(&r);
        r.m[0] = a->m[0] * b->m[0] + a->m[4] * b->m[1];
        r.m[1] = a->m[1] * b->m[0] + a->m[5] * b->m[1];
        r.m[4] = a->m[0] * b->m[4] + a->m[4] * b->m[5];
        r.m[5] = a->m[1] * b->m[4] + a->m[5] * b->m[5];
        r.m[12] = a->m[0] * b->m[12] + a->m[4] * b->m[13] + a->m[12];
        r.m[13] = a->m[1] * b->m[12] + a->m[5] * b->m[13] + a->m[13];
        r.is_2d = 1;
        *out = r;
        return;
    }
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            r.m[col * 4 + row] =
                a->m[0 * 4 + row] * b->m[col * 4 + 0] +
                a->m[1 * 4 + row] * b->m[col * 4 + 1] +
                a->m[2 * 4 + row] * b->m[col * 4 + 2] +
                a->m[3 * 4 + row] * b->m[col * 4 + 3];
        }
    }
    r.is_2d = 0;
    *out = r;
}

int canvask_mat_invert(const canvask_mat_t* m, canvask_mat_t* out)
{
    if (m->is_2d) {
        double det = m->m[0] * m->m[5] - m->m[1] * m->m[4];
        if (!isfinite(det) || det == 0.0) {
            for (int i = 0; i < 16; i++) out->m[i] = (double)NAN;
            out->is_2d = 1;
            return CANVASK_ERR_INVAL;
        }
        double inv = 1.0 / det;
        canvask_mat_t r;
        canvask_mat_identity(&r);
        r.m[0] = m->m[5] * inv;
        r.m[1] = -m->m[1] * inv;
        r.m[4] = -m->m[4] * inv;
        r.m[5] = m->m[0] * inv;
        r.m[12] = (m->m[4] * m->m[13] - m->m[5] * m->m[12]) * inv;
        r.m[13] = (m->m[1] * m->m[12] - m->m[0] * m->m[13]) * inv;
        *out = r;
        return CANVASK_OK;
    }

    const double* a = m->m;
    double inv[16];
    inv[0] = a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4] = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8] = a[4]*a[9]*a[15] - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14] + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
    inv[1] = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5] = a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9] = -a[0]*a[9]*a[15] + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] = a[0]*a[9]*a[14] - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
    inv[2] = a[1]*a[6]*a[15] - a[1]*a[7]*a[14] - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7] - a[13]*a[3]*a[6];
    inv[6] = -a[0]*a[6]*a[15] + a[0]*a[7]*a[14] + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7] + a[12]*a[3]*a[6];
    inv[10] = a[0]*a[5]*a[15] - a[0]*a[7]*a[13] - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7] - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14] + a[0]*a[6]*a[13] + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6] + a[12]*a[2]*a[5];
    inv[3] = -a[1]*a[6]*a[11] + a[1]*a[7]*a[10] + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7] + a[9]*a[3]*a[6];
    inv[7] = a[0]*a[6]*a[11] - a[0]*a[7]*a[10] - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7] - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11] + a[0]*a[7]*a[9] + a[4]*a[1]*a[11] - a[4]*a[3]*a[9] - a[8]*a[1]*a[7] + a[8]*a[3]*a[5];
    inv[15] = a[0]*a[5]*a[10] - a[0]*a[6]*a[9] - a[4]*a[1]*a[10] + a[4]*a[2]*a[9] + a[8]*a[1]*a[6] - a[8]*a[2]*a[5];

    double det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (!isfinite(det) || det == 0.0) {
        for (int i = 0; i < 16; i++) out->m[i] = (double)NAN;
        out->is_2d = 0;
        return CANVASK_ERR_INVAL;
    }
    double id = 1.0 / det;
    for (int i = 0; i < 16; i++) out->m[i] = inv[i] * id;
    out->is_2d = 0;
    return CANVASK_OK;
}

void canvask_mat_translate(canvask_mat_t* m, double tx, double ty, double tz)
{
    canvask_mat_t t;
    canvask_mat_identity(&t);
    t.m[12] = tx;
    t.m[13] = ty;
    t.m[14] = tz;
    if (tz != 0.0) t.is_2d = 0;
    canvask_mat_mul(m, &t, m);
}

void canvask_mat_scale(canvask_mat_t* m, double sx, double sy, double sz, double ox, double oy, double oz)
{
    if (ox != 0.0 || oy != 0.0 || oz != 0.0)
        canvask_mat_translate(m, ox, oy, oz);
    canvask_mat_t s;
    canvask_mat_identity(&s);
    s.m[0] = sx;
    s.m[5] = sy;
    s.m[10] = sz;
    if (sz != 1.0) s.is_2d = 0;
    canvask_mat_mul(m, &s, m);
    if (ox != 0.0 || oy != 0.0 || oz != 0.0)
        canvask_mat_translate(m, -ox, -oy, -oz);
}

void canvask_mat_rotate_axis(canvask_mat_t* m, double x, double y, double z, double deg)
{
    double len = sqrt(x * x + y * y + z * z);
    if (len == 0.0) return;
    x /= len; y /= len; z /= len;
    double rad = deg * (M_PI / 180.0);
    double c = cos(rad), s = sin(rad), ic = 1.0 - c;
    canvask_mat_t r;
    canvask_mat_identity(&r);
    if (x == 0.0 && y == 0.0 && (z == 1.0 || z == -1.0)) {
        double sz = z * s;
        r.m[0] = c;  r.m[4] = -sz;
        r.m[1] = sz; r.m[5] = c;
        r.is_2d = 1;
    } else {
        r.m[0] = x*x*ic + c;     r.m[4] = x*y*ic - z*s; r.m[8]  = x*z*ic + y*s;
        r.m[1] = y*x*ic + z*s;   r.m[5] = y*y*ic + c;   r.m[9]  = y*z*ic - x*s;
        r.m[2] = z*x*ic - y*s;   r.m[6] = z*y*ic + x*s; r.m[10] = z*z*ic + c;
        r.is_2d = 0;
    }
    canvask_mat_mul(m, &r, m);
}

void canvask_mat_rotate(canvask_mat_t* m, double rx_deg, double ry_deg, double rz_deg)
{
    if (rz_deg != 0.0) canvask_mat_rotate_axis(m, 0.0, 0.0, 1.0, rz_deg);
    if (ry_deg != 0.0) canvask_mat_rotate_axis(m, 0.0, 1.0, 0.0, ry_deg);
    if (rx_deg != 0.0) canvask_mat_rotate_axis(m, 1.0, 0.0, 0.0, rx_deg);
}

void canvask_mat_skew_x(canvask_mat_t* m, double deg)
{
    canvask_mat_t k;
    canvask_mat_identity(&k);
    k.m[4] = tan(deg * (M_PI / 180.0));
    canvask_mat_mul(m, &k, m);
}

void canvask_mat_skew_y(canvask_mat_t* m, double deg)
{
    canvask_mat_t k;
    canvask_mat_identity(&k);
    k.m[1] = tan(deg * (M_PI / 180.0));
    canvask_mat_mul(m, &k, m);
}

void canvask_mat_flip_x(canvask_mat_t* m)
{
    canvask_mat_scale(m, -1.0, 1.0, 1.0, 0.0, 0.0, 0.0);
}

void canvask_mat_flip_y(canvask_mat_t* m)
{
    canvask_mat_scale(m, 1.0, -1.0, 1.0, 0.0, 0.0, 0.0);
}

canvask_pt_t canvask_mat_transform_pt(const canvask_mat_t* m, canvask_pt_t p)
{
    canvask_pt_t r;
    if (m->is_2d && p.z == 0.0 && p.w == 1.0) {
        r.x = m->m[0] * p.x + m->m[4] * p.y + m->m[12];
        r.y = m->m[1] * p.x + m->m[5] * p.y + m->m[13];
        r.z = 0.0;
        r.w = 1.0;
        return r;
    }
    r.x = m->m[0] * p.x + m->m[4] * p.y + m->m[8] * p.z + m->m[12] * p.w;
    r.y = m->m[1] * p.x + m->m[5] * p.y + m->m[9] * p.z + m->m[13] * p.w;
    r.z = m->m[2] * p.x + m->m[6] * p.y + m->m[10] * p.z + m->m[14] * p.w;
    r.w = m->m[3] * p.x + m->m[7] * p.y + m->m[11] * p.z + m->m[15] * p.w;
    return r;
}

void canvask_mat_to_string(const canvask_mat_t* m, char* buf, size_t cap)
{
    if (!buf || cap == 0) return;
    if (m->is_2d) {
        snprintf(buf, cap, "matrix(%.15g, %.15g, %.15g, %.15g, %.15g, %.15g)",
                 m->m[0], m->m[1], m->m[4], m->m[5], m->m[12], m->m[13]);
    } else {
        snprintf(buf, cap,
                 "matrix3d(%.15g, %.15g, %.15g, %.15g, %.15g, %.15g, %.15g, %.15g, "
                 "%.15g, %.15g, %.15g, %.15g, %.15g, %.15g, %.15g, %.15g)",
                 m->m[0], m->m[1], m->m[2], m->m[3],
                 m->m[4], m->m[5], m->m[6], m->m[7],
                 m->m[8], m->m[9], m->m[10], m->m[11],
                 m->m[12], m->m[13], m->m[14], m->m[15]);
    }
}

static void skip_ws(const char** p)
{
    while (**p && isspace((unsigned char)**p)) (*p)++;
}

static int parse_css_angle_deg(const char** p, double* out_deg)
{
    skip_ws(p);
    char* end = NULL;
    double v = strtod(*p, &end);
    if (end == *p) return -1;
    *p = end;
    if (strncmp(*p, "deg", 3) == 0) { *p += 3; *out_deg = v; return 0; }
    if (strncmp(*p, "rad", 3) == 0) { *p += 3; *out_deg = v * (180.0 / M_PI); return 0; }
    if (strncmp(*p, "grad", 4) == 0) { *p += 4; *out_deg = v * 0.9; return 0; }
    if (strncmp(*p, "turn", 4) == 0) { *p += 4; *out_deg = v * 360.0; return 0; }
    if (v == 0.0) { *out_deg = 0.0; return 0; }
    return -1;
}

static int parse_css_len_px(const char** p, double* out_px)
{
    skip_ws(p);
    char* end = NULL;
    double v = strtod(*p, &end);
    if (end == *p) return -1;
    *p = end;
    if (strncmp(*p, "px", 2) == 0) { *p += 2; *out_px = v; return 0; }
    if (strncmp(*p, "pt", 2) == 0) { *p += 2; *out_px = v * (96.0 / 72.0); return 0; }
    if (strncmp(*p, "em", 2) == 0 || strncmp(*p, "rem", 3) == 0) {
        *p += (**p == 'r') ? 3 : 2;
        *out_px = v * 16.0;
        return 0;
    }
    if (v == 0.0) { *out_px = 0.0; return 0; }
    return -1;
}

static int parse_css_num(const char** p, double* out)
{
    skip_ws(p);
    char* end = NULL;
    double v = strtod(*p, &end);
    if (end == *p) return -1;
    *p = end;
    *out = v;
    return 0;
}

int canvask_mat_parse_css(const char* s, canvask_mat_t* out)
{
    canvask_mat_identity(out);
    if (!s) return CANVASK_OK;
    const char* p = s;
    skip_ws(&p);
    if (*p == '\0' || strcmp(p, "none") == 0) return CANVASK_OK;

    while (*p) {
        skip_ws(&p);
        if (!*p) break;
        const char* name_start = p;
        while (*p && (isalnum((unsigned char)*p) || *p == '-')) p++;
        size_t nlen = (size_t)(p - name_start);
        skip_ws(&p);
        if (*p != '(') return CANVASK_ERR_SYNTAX;
        p++;

        char fn[32];
        if (nlen == 0 || nlen >= sizeof(fn)) return CANVASK_ERR_SYNTAX;
        for (size_t i = 0; i < nlen; i++) fn[i] = (char)tolower((unsigned char)name_start[i]);
        fn[nlen] = '\0';

        if (strcmp(fn, "matrix") == 0) {
            double v[6];
            for (int i = 0; i < 6; i++) {
                if (i > 0) { skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++; }
                if (parse_css_num(&p, &v[i]) != 0) return CANVASK_ERR_SYNTAX;
            }
            canvask_mat_t m2;
            canvask_mat_from_2d(&m2, v[0], v[1], v[2], v[3], v[4], v[5]);
            canvask_mat_mul(out, &m2, out);
        } else if (strcmp(fn, "matrix3d") == 0) {
            canvask_mat_t m3;
            for (int i = 0; i < 16; i++) {
                if (i > 0) { skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++; }
                if (parse_css_num(&p, &m3.m[i]) != 0) return CANVASK_ERR_SYNTAX;
            }
            m3.is_2d = 0;
            canvask_mat_mul(out, &m3, out);
        } else if (strcmp(fn, "translate") == 0) {
            double tx = 0.0, ty = 0.0;
            if (parse_css_len_px(&p, &tx) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p);
            if (*p == ',') { p++; if (parse_css_len_px(&p, &ty) != 0) return CANVASK_ERR_SYNTAX; }
            canvask_mat_translate(out, tx, ty, 0.0);
        } else if (strcmp(fn, "translatex") == 0) {
            double tx = 0.0;
            if (parse_css_len_px(&p, &tx) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_translate(out, tx, 0.0, 0.0);
        } else if (strcmp(fn, "translatey") == 0) {
            double ty = 0.0;
            if (parse_css_len_px(&p, &ty) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_translate(out, 0.0, ty, 0.0);
        } else if (strcmp(fn, "translatez") == 0) {
            double tz = 0.0;
            if (parse_css_len_px(&p, &tz) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_translate(out, 0.0, 0.0, tz);
        } else if (strcmp(fn, "translate3d") == 0) {
            double tx = 0.0, ty = 0.0, tz = 0.0;
            if (parse_css_len_px(&p, &tx) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_len_px(&p, &ty) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_len_px(&p, &tz) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_translate(out, tx, ty, tz);
        } else if (strcmp(fn, "scale") == 0) {
            double sx = 1.0, sy = 1.0;
            if (parse_css_num(&p, &sx) != 0) return CANVASK_ERR_SYNTAX;
            sy = sx;
            skip_ws(&p);
            if (*p == ',') { p++; if (parse_css_num(&p, &sy) != 0) return CANVASK_ERR_SYNTAX; }
            canvask_mat_scale(out, sx, sy, 1.0, 0.0, 0.0, 0.0);
        } else if (strcmp(fn, "scalex") == 0) {
            double sx = 1.0;
            if (parse_css_num(&p, &sx) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_scale(out, sx, 1.0, 1.0, 0.0, 0.0, 0.0);
        } else if (strcmp(fn, "scaley") == 0) {
            double sy = 1.0;
            if (parse_css_num(&p, &sy) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_scale(out, 1.0, sy, 1.0, 0.0, 0.0, 0.0);
        } else if (strcmp(fn, "scalez") == 0) {
            double sz = 1.0;
            if (parse_css_num(&p, &sz) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_scale(out, 1.0, 1.0, sz, 0.0, 0.0, 0.0);
        } else if (strcmp(fn, "scale3d") == 0) {
            double sx = 1.0, sy = 1.0, sz = 1.0;
            if (parse_css_num(&p, &sx) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_num(&p, &sy) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_num(&p, &sz) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_scale(out, sx, sy, sz, 0.0, 0.0, 0.0);
        } else if (strcmp(fn, "rotate") == 0 || strcmp(fn, "rotatez") == 0) {
            double deg = 0.0;
            if (parse_css_angle_deg(&p, &deg) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_rotate_axis(out, 0.0, 0.0, 1.0, deg);
        } else if (strcmp(fn, "rotatex") == 0) {
            double deg = 0.0;
            if (parse_css_angle_deg(&p, &deg) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_rotate_axis(out, 1.0, 0.0, 0.0, deg);
        } else if (strcmp(fn, "rotatey") == 0) {
            double deg = 0.0;
            if (parse_css_angle_deg(&p, &deg) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_rotate_axis(out, 0.0, 1.0, 0.0, deg);
        } else if (strcmp(fn, "rotate3d") == 0) {
            double x = 0.0, y = 0.0, z = 0.0, deg = 0.0;
            if (parse_css_num(&p, &x) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_num(&p, &y) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_num(&p, &z) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p); if (*p != ',') return CANVASK_ERR_SYNTAX; p++;
            if (parse_css_angle_deg(&p, &deg) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_rotate_axis(out, x, y, z, deg);
        } else if (strcmp(fn, "skew") == 0) {
            double ax = 0.0, ay = 0.0;
            if (parse_css_angle_deg(&p, &ax) != 0) return CANVASK_ERR_SYNTAX;
            skip_ws(&p);
            if (*p == ',') { p++; if (parse_css_angle_deg(&p, &ay) != 0) return CANVASK_ERR_SYNTAX; }
            canvask_mat_t k;
            canvask_mat_identity(&k);
            k.m[4] = tan(ax * (M_PI / 180.0));
            k.m[1] = tan(ay * (M_PI / 180.0));
            canvask_mat_mul(out, &k, out);
        } else if (strcmp(fn, "skewx") == 0) {
            double ax = 0.0;
            if (parse_css_angle_deg(&p, &ax) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_skew_x(out, ax);
        } else if (strcmp(fn, "skewy") == 0) {
            double ay = 0.0;
            if (parse_css_angle_deg(&p, &ay) != 0) return CANVASK_ERR_SYNTAX;
            canvask_mat_skew_y(out, ay);
        } else if (strcmp(fn, "perspective") == 0) {
            double d = 0.0;
            if (parse_css_len_px(&p, &d) != 0 || d <= 0.0) return CANVASK_ERR_SYNTAX;
            canvask_mat_t pm;
            canvask_mat_identity(&pm);
            pm.m[11] = -1.0 / d;
            pm.is_2d = 0;
            canvask_mat_mul(out, &pm, out);
        } else {
            return CANVASK_ERR_SYNTAX;
        }

        skip_ws(&p);
        if (*p != ')') return CANVASK_ERR_SYNTAX;
        p++;
    }
    return CANVASK_OK;
}
