static uint32_t uw_blend_rgba(uint32_t bg, uint32_t fg, unsigned a)
{
    unsigned ia = 255 - a;
    unsigned r = (((fg >> 24) & 0xFFu) * a + ((bg >> 24) & 0xFFu) * ia + 127) / 255;
    unsigned g = (((fg >> 16) & 0xFFu) * a + ((bg >> 16) & 0xFFu) * ia + 127) / 255;
    unsigned b = (((fg >> 8) & 0xFFu) * a + ((bg >> 8) & 0xFFu) * ia + 127) / 255;
    return (r << 24) | (g << 16) | (b << 8) | 0xFFu;
}

static uint32_t uw_with_alpha(uint32_t rgba, unsigned a)
{
    return (rgba & 0xFFFFFF00u) | (a & 0xFFu);
}

static void uw_draw_arc_tris(dyn_ui_t* ui, float cx, float cy, float r_in, float r_out, float a0, float a1, int segs, uint32_t color)
{
    dyn_ui_vertex v[64 * 6];
    int i, n = segs < 2 ? 2 : segs > 64 ? 64
                                        : segs;
    float da = (a1 - a0) / (float)n;
    float c0 = cosf(a0), s0 = sinf(a0);
    if (!(r_out > r_in) || !(color & 0xFFu))
        return;
    for (i = 0; i < n; i++) {
        float a = a0 + da * (float)(i + 1);
        float c1 = cosf(a), s1 = sinf(a);
        dyn_ui_vertex* q = v + i * 6;
        q[0].x = cx + c0 * r_in, q[0].y = cy + s0 * r_in;
        q[1].x = cx + c0 * r_out, q[1].y = cy + s0 * r_out;
        q[2].x = cx + c1 * r_out, q[2].y = cy + s1 * r_out;
        q[3] = q[0];
        q[4] = q[2];
        q[5].x = cx + c1 * r_in, q[5].y = cy + s1 * r_in;
        c0 = c1;
        s0 = s1;
    }
    dyn_ui_triangles(ui, v, (uint32_t)(n * 6), color);
}

static void uw_draw_circle_tris(dyn_ui_t* ui, float cx, float cy, float r, int segs, uint32_t color)
{
    dyn_ui_vertex v[48 * 3];
    int i, n = segs < 6 ? 6 : segs > 48 ? 48
                                        : segs;
    float da = 6.283185307f / (float)n;
    float c0 = 1.0f, s0 = 0.0f;
    if (!(r > 0) || !(color & 0xFFu))
        return;
    for (i = 0; i < n; i++) {
        float a = da * (float)(i + 1);
        float c1 = cosf(a), s1 = sinf(a);
        dyn_ui_vertex* q = v + i * 3;
        q[0].x = cx, q[0].y = cy;
        q[1].x = cx + c0 * r, q[1].y = cy + s0 * r;
        q[2].x = cx + c1 * r, q[2].y = cy + s1 * r;
        c0 = c1;
        s0 = s1;
    }
    dyn_ui_triangles(ui, v, (uint32_t)(n * 3), color);
}

static void uw_draw_seg(dyn_ui_t* ui, float x0, float y0, float x1, float y1, float thick, uint32_t color)
{
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    float h = thick * 0.5f, nx, ny;
    dyn_ui_vertex v[6];
    if (!(len > 1e-4f) || !(h > 0) || !(color & 0xFFu))
        return;
    nx = -dy / len * h;
    ny = dx / len * h;
    v[0].x = x0 + nx, v[0].y = y0 + ny;
    v[1].x = x1 + nx, v[1].y = y1 + ny;
    v[2].x = x1 - nx, v[2].y = y1 - ny;
    v[3] = v[0];
    v[4] = v[2];
    v[5].x = x0 - nx, v[5].y = y0 - ny;
    dyn_ui_triangles(ui, v, 6, color);
}

static void uw_hsv_to_rgb(float h, float s, float v, uint8_t* r, uint8_t* g, uint8_t* b)
{
    float c = v * s;
    float hp = fmodf(h < 0 ? h + 360.0f : h, 360.0f) / 60.0f;
    float x = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float m = v - c;
    float rf = 0, gf = 0, bf = 0;
    if (hp < 1.0f)
        rf = c, gf = x;
    else if (hp < 2.0f)
        rf = x, gf = c;
    else if (hp < 3.0f)
        gf = c, bf = x;
    else if (hp < 4.0f)
        gf = x, bf = c;
    else if (hp < 5.0f)
        rf = x, bf = c;
    else
        rf = c, bf = x;
    *r = (uint8_t)lroundf(ui_finite((rf + m) * 255.0f, 0, 255));
    *g = (uint8_t)lroundf(ui_finite((gf + m) * 255.0f, 0, 255));
    *b = (uint8_t)lroundf(ui_finite((bf + m) * 255.0f, 0, 255));
}

static void uw_rgb_to_hsv(uint32_t rgba, float* h, float* s, float* v)
{
    float r = (float)((rgba >> 24) & 0xFFu) * (1.0f / 255.0f);
    float g = (float)((rgba >> 16) & 0xFFu) * (1.0f / 255.0f);
    float b = (float)((rgba >> 8) & 0xFFu) * (1.0f / 255.0f);
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 1e-6f ? d / mx : 0.0f;
    if (d > 1e-6f) {
        float hh;
        if (mx == r)
            hh = fmodf((g - b) / d, 6.0f);
        else if (mx == g)
            hh = (b - r) / d + 2.0f;
        else
            hh = (r - g) / d + 4.0f;
        hh *= 60.0f;
        if (hh < 0)
            hh += 360.0f;
        *h = hh;
    }
}

int dyn_ui_w_alert(dyn_ui_t* ui, const char* title, size_t tn, const char* msg, size_t mn, int kind, int closable, dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    uint32_t sem = kind == DYN_UI_ALERT_SUCCESS ? t->success : kind == DYN_UI_ALERT_WARNING ? t->warning
        : kind == DYN_UI_ALERT_ERROR                                                        ? t->error
                                                                                            : t->info;
    uint32_t bg = uw_blend_rgba(t->panel, sem, 34);
    uint32_t bd = uw_blend_rgba(t->border, sem, 150);
    dyn_ui_id id = uw_id(ui, title, tn);
    dyn_ui_layout box = uw_l(width, UW_FIT);
    dyn_ui_style bs = uw_s(bg, bd, t->border_w, t->radius);
    dyn_ui_layout bar = uw_l(UW_FIXED(uw_px(ui, 4)), UW_GROW(1));
    dyn_ui_style bar_s = uw_s(sem, 0, 0, fminf(t->radius, uw_px(ui, 2)));
    dyn_ui_layout body = uw_l(UW_GROW(1), UW_FIT);
    float lh = uw_lh(ui), iz = uw_lhx(ui, 1.15f);
    int open = 1;
    box.dir = DYN_UI_ROW;
    box.gap = t->pad_x;
    box.align_y = DYN_UI_START;
    uw_pad(&box, t->window_pad, t->window_pad);
    dyn_ui_open(ui, id, &box, &bs);
    dyn_ui_open(ui, 0, &bar, &bar_s);
    dyn_ui_close(ui);
    {
        dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
        dyn_ui_style is = uw_s(sem, 0, 0, iz * 0.5f);
        float th = fmaxf(uw_hair(ui) * 1.5f, roundf(iz * 0.13f));
        il.align_x = il.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &il, &is);
        if (kind == DYN_UI_ALERT_SUCCESS) {
            uw_draw_seg(ui, iz * 0.26f, iz * 0.52f, iz * 0.44f, iz * 0.70f, th, t->on_accent);
            uw_draw_seg(ui, iz * 0.42f, iz * 0.70f, iz * 0.75f, iz * 0.32f, th, t->on_accent);
        } else if (kind == DYN_UI_ALERT_ERROR) {
            uw_draw_seg(ui, iz * 0.30f, iz * 0.30f, iz * 0.70f, iz * 0.70f, th, t->on_accent);
            uw_draw_seg(ui, iz * 0.70f, iz * 0.30f, iz * 0.30f, iz * 0.70f, th, t->on_accent);
        } else if (kind == DYN_UI_ALERT_WARNING) {
            uw_draw_seg(ui, iz * 0.50f, iz * 0.24f, iz * 0.50f, iz * 0.56f, th, t->on_accent);
            uw_draw_circle_tris(ui, iz * 0.50f, iz * 0.73f, th * 0.65f, 8, t->on_accent);
        } else {
            uw_draw_circle_tris(ui, iz * 0.50f, iz * 0.29f, th * 0.65f, 8, t->on_accent);
            uw_draw_seg(ui, iz * 0.50f, iz * 0.44f, iz * 0.50f, iz * 0.76f, th, t->on_accent);
        }
        dyn_ui_close(ui);
    }
    body.dir = DYN_UI_COLUMN;
    body.gap = uw_px(ui, 2);
    dyn_ui_open(ui, 0, &body, NULL);
    if (uw_shown(title, tn))
        uw_label_fit(ui, title, uw_shown(title, tn), t->text);
    if (mn)
        dyn_ui_text(ui, 0, msg, mn, t->font, t->font_px, t->text_dim, DYN_UI_TEXT_WRAP, DYN_UI_START);
    dyn_ui_close(ui);
    if (closable) {
        dyn_ui_id cid = uw_sub(id, 31);
        uint32_t cb = dyn_ui_interact(ui, cid, DYN_UI_FOCUSABLE);
        dyn_ui_layout cl = uw_l(UW_FIXED(lh), UW_FIXED(lh));
        dyn_ui_style cs = uw_s((cb & (DYN_UI_HOT | DYN_UI_ACTIVE)) ? t->button_hot : 0, uw_border(ui, cid), t->border_w, t->radius);
        cl.interactive = 1;
        dyn_ui_open(ui, cid, &cl, &cs);
        uw_cross(ui, t->text_dim);
        dyn_ui_close(ui);
        if (uw_activated(ui, cid, cb))
            open = 0;
    }
    dyn_ui_close(ui);
    return open;
}

void dyn_ui_w_stat(dyn_ui_t* ui, const char* label, size_t ln, const char* val, size_t vn, const char* delta, size_t dn, int trend, const double* spark,
    int nspark, uint32_t color, float width, float shadow)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, label, ln);
    dyn_ui_layout box = uw_l(width > 0 ? UW_FIXED(width) : UW_GROW(1), UW_FIT);
    dyn_ui_style bs = uw_s(t->panel, t->border, t->border_w, t->radius);
    uint32_t accent = color ? color : t->accent;
    float big_px = ui_finite(uw_px(ui, roundf(t->font_px / ui->scale * 1.5f)), 1.0f, 512.0f);
    bs.shadow = shadow;
    box.dir = DYN_UI_COLUMN;
    box.gap = t->spacing;
    uw_pad(&box, t->window_pad, t->window_pad);
    dyn_ui_open(ui, id, &box, &bs);
    if (uw_shown(label, ln) || dn) {
        dyn_ui_layout hr = uw_l(UW_GROW(1), UW_FIT);
        hr.dir = DYN_UI_ROW;
        hr.gap = t->pad_x;
        hr.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &hr, NULL);
        if (uw_shown(label, ln))
            uw_label_fit(ui, label, uw_shown(label, ln), t->text_dim);
        uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED(1)), 0);
        if (dn) {
            uint32_t tc = trend == DYN_UI_TREND_UP ? t->success : trend == DYN_UI_TREND_DOWN ? t->error
                                                                                             : t->text_dim;
            uint32_t pill = uw_blend_rgba(t->panel, tc, 42);
            dyn_ui_layout pl = uw_l(UW_FIT, UW_FIT);
            dyn_ui_style ps = uw_s(pill, 0, 0, t->radius > 0 ? roundf(uw_lh(ui) * 0.5f) : 0);
            pl.dir = DYN_UI_ROW;
            pl.gap = uw_px(ui, 3);
            pl.align_y = DYN_UI_CENTER;
            uw_pad(&pl, uw_px(ui, 5), uw_px(ui, 1));
            dyn_ui_open(ui, 0, &pl, &ps);
            if (trend != DYN_UI_TREND_FLAT) {
                float tz = uw_px(ui, 7);
                dyn_ui_layout tl = uw_l(UW_FIXED(tz), UW_FIXED(tz));
                dyn_ui_vertex tv[3];
                if (trend == DYN_UI_TREND_UP) {
                    tv[0].x = tz * 0.50f, tv[0].y = tz * 0.16f;
                    tv[1].x = tz * 0.88f, tv[1].y = tz * 0.82f;
                    tv[2].x = tz * 0.12f, tv[2].y = tz * 0.82f;
                } else {
                    tv[0].x = tz * 0.12f, tv[0].y = tz * 0.18f;
                    tv[1].x = tz * 0.88f, tv[1].y = tz * 0.18f;
                    tv[2].x = tz * 0.50f, tv[2].y = tz * 0.84f;
                }
                dyn_ui_open(ui, 0, &tl, NULL);
                dyn_ui_triangles(ui, tv, 3, tc);
                dyn_ui_close(ui);
            }
            uw_text(ui, delta, dn, tc);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    if (vn)
        dyn_ui_text(ui, 0, val, vn, uw_font(ui, big_px), big_px, t->text, DYN_UI_TEXT_ELLIPSIS, DYN_UI_START);
    if (spark && nspark >= 2) {
        double lo = (double)INFINITY, hi = -(double)INFINITY;
        int k;
        dyn_ui_layout sl = uw_l(UW_GROW(1), UW_FIXED(uw_px(ui, 26)));
        for (k = 0; k < nspark; k++)
            if (isfinite(spark[k])) {
                if (spark[k] < lo)
                    lo = spark[k];
                if (spark[k] > hi)
                    hi = spark[k];
            }
        if (!(lo < hi)) {
            lo = isfinite(lo) ? lo - 1 : 0;
            hi = lo + 2;
        }
        dyn_ui_open(ui, 0, &sl, NULL);
        {
            int lim = nspark <= 256 ? nspark : 256;
            dyn_ui_vertex* pts = ui_polyline_points(ui, (uint32_t)lim, accent, 1.5f * ui->scale);
            if (pts) {
                float inv = 1.0f / (float)(lim - 1);
                for (k = 0; k < lim; k++) {
                    int idx = nspark <= 256 ? k : (int)((int64_t)k * (nspark - 1) / (lim - 1));
                    pts[k].x = ui_finite((float)k * inv, 0, 1);
                    pts[k].y = ui_finite(1.0f - uw_frac(spark[idx], lo, hi), 0, 1);
                }
            }
        }
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
}

static void uw_fmt_axis(char* buf, size_t cap, double v)
{
    double av = fabs(v);
    if (!isfinite(v))
        snprintf(buf, cap, "%s", v != v ? "NaN" : v > 0 ? "inf"
                                                        : "-inf");
    else if (av >= 1e9)
        snprintf(buf, cap, "%.2g", v);
    else if (av >= 1e6)
        snprintf(buf, cap, "%.1fM", v * 1e-6);
    else if (av >= 1e3)
        snprintf(buf, cap, "%.1fk", v * 1e-3);
    else if (av >= 100 || v == floor(v))
        snprintf(buf, cap, "%.0f", v);
    else
        snprintf(buf, cap, "%.1f", v);
}

void dyn_ui_w_chart(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_chart_series* series, int nseries, int type, double lo, double hi, float h, int flags)
{
    static const uint32_t palette[8] = { 0x3D7EFFFFu, 0x2EA043FFu, 0xD29922FFu, 0xF85149FFu, 0xA371F7FFu, 0x2DD4BFFFu, 0xF472B6FFu, 0xFB923CFFu };
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n), pid = uw_sub(id, 41);
    dyn_ui_layout wrap = uw_l(UW_GROW(1), UW_FIT);
    float plot_h = h > 0 ? h : uw_px(ui, 160), lh = uw_lh(ui);
    int i, k, max_cnt = 0;
    int show_grid = (flags & DYN_UI_CHART_GRID) != 0;
    int show_legend = (flags & DYN_UI_CHART_LEGEND) != 0;
    int show_axes = (flags & DYN_UI_CHART_AXES) != 0;
    int show_hover = (flags & DYN_UI_CHART_HOVER) != 0;
    uint32_t cols[16];
    dyn_ui_rect pbox;
    int hover_idx = -1, has_pbox = 0;
    float hover_x = 0;
    if (nseries > 16)
        nseries = 16;
    for (i = 0; i < nseries; i++) {
        cols[i] = series[i].color ? series[i].color : palette[i & 7];
        if (series[i].count > max_cnt)
            max_cnt = series[i].count;
    }
    if (!(lo < hi)) {
        lo = (double)INFINITY;
        hi = -(double)INFINITY;
        for (i = 0; i < nseries; i++) {
            const double* v = series[i].values;
            int cnt = series[i].count;
            for (k = 0; k < cnt; k++)
                if (isfinite(v[k])) {
                    if (v[k] < lo)
                        lo = v[k];
                    if (v[k] > hi)
                        hi = v[k];
                }
        }
        if (type == DYN_UI_CHART_BAR && lo > 0)
            lo = 0;
        if (!(lo < hi)) {
            lo = isfinite(lo) ? lo - 1 : 0;
            hi = lo + 2;
        }
    }
    wrap.dir = DYN_UI_COLUMN;
    wrap.gap = t->spacing;
    dyn_ui_open(ui, id, &wrap, NULL);
    if (show_legend && nseries > 0) {
        dyn_ui_layout lg = uw_l(UW_GROW(1), UW_FIT);
        lg.dir = DYN_UI_ROW;
        lg.wrap = 1;
        lg.gap = t->pad_x * 2;
        lg.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &lg, NULL);
        for (i = 0; i < nseries; i++) {
            dyn_ui_layout it = uw_l(UW_FIT, UW_FIT);
            float dz = uw_px(ui, 7);
            dyn_ui_layout dot = uw_l(UW_FIXED(dz), UW_FIXED(dz));
            dyn_ui_style ds = uw_s(cols[i], 0, 0, t->radius > 0 ? dz * 0.5f : 0);
            it.dir = DYN_UI_ROW;
            it.gap = uw_px(ui, 5);
            it.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &it, NULL);
            dyn_ui_open(ui, 0, &dot, &ds);
            dyn_ui_close(ui);
            uw_text(ui, series[i].name, series[i].name_n, t->text_dim);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    {
        dyn_ui_layout row = uw_l(UW_GROW(1), UW_FIXED(plot_h));
        row.dir = DYN_UI_ROW;
        row.gap = uw_px(ui, 6);
        dyn_ui_open(ui, 0, &row, NULL);
        if (show_axes) {
            char bmax[24], bmid[24], bmin[24];
            dyn_ui_layout ax = uw_l(UW_FIXED(uw_px(ui, 44)), UW_GROW(1));
            uw_fmt_axis(bmax, sizeof(bmax), hi);
            uw_fmt_axis(bmid, sizeof(bmid), lo * 0.5 + hi * 0.5);
            uw_fmt_axis(bmin, sizeof(bmin), lo);
            ax.dir = DYN_UI_COLUMN;
            ax.align_x = DYN_UI_END;
            dyn_ui_open(ui, 0, &ax, NULL);
            uw_text(ui, bmax, strlen(bmax), t->text_dim);
            uw_rect(ui, uw_l(UW_FIXED(1), UW_GROW(1)), 0);
            uw_text(ui, bmid, strlen(bmid), t->text_dim);
            uw_rect(ui, uw_l(UW_FIXED(1), UW_GROW(1)), 0);
            uw_text(ui, bmin, strlen(bmin), t->text_dim);
            dyn_ui_close(ui);
        }
        {
            dyn_ui_layout pl = uw_l(UW_GROW(1), UW_GROW(1));
            dyn_ui_style ps = uw_s(t->frame, t->border, t->border_w, t->radius);
            uint32_t pbits = show_hover ? dyn_ui_interact(ui, pid, 0) : 0;
            pl.interactive = (uint8_t)show_hover;
            pl.clip_x = pl.clip_y = DYN_UI_CLIP_ONLY;
            uw_pad(&pl, t->border_w + uw_px(ui, 4), t->border_w + uw_px(ui, 6));
            dyn_ui_open(ui, pid, &pl, &ps);
            has_pbox = dyn_ui_box(ui, pid, &pbox);
            if (show_grid) {
                uint32_t gc = uw_with_alpha(t->border, 70);
                int g;
                for (g = 0; g <= 4; g++) {
                    dyn_ui_vertex* pts = ui_polyline_points(ui, 2, gc, uw_hair(ui));
                    if (pts) {
                        float gy = (float)g * 0.25f;
                        pts[0].x = 0.0f;
                        pts[0].y = gy;
                        pts[1].x = 1.0f;
                        pts[1].y = gy;
                    }
                }
            }
            if (type == DYN_UI_CHART_BAR && nseries > 0 && max_cnt > 0) {
                int bars_n = max_cnt <= 256 ? max_cnt : 256;
                dyn_ui_layout br = uw_l(UW_GROW(1), UW_GROW(1));
                br.dir = DYN_UI_ROW;
                br.gap = uw_px(ui, 4);
                dyn_ui_open(ui, 0, &br, NULL);
                for (k = 0; k < bars_n; k++) {
                    dyn_ui_layout grp = uw_l(UW_GROW(1), UW_GROW(1));
                    grp.dir = DYN_UI_ROW;
                    grp.gap = uw_px(ui, 1);
                    dyn_ui_open(ui, 0, &grp, NULL);
                    for (i = 0; i < nseries; i++) {
                        dyn_ui_layout cl = uw_l(UW_GROW(1), UW_GROW(1));
                        float f = k < series[i].count ? uw_frac(series[i].values[k], lo, hi) : 0.0f;
                        cl.dir = DYN_UI_COLUMN;
                        cl.align_y = DYN_UI_END;
                        dyn_ui_open(ui, 0, &cl, NULL);
                        if (f > 0.002f) {
                            dyn_ui_layout bl = uw_l(UW_GROW(1), UW_PCT(f));
                            dyn_ui_style bs = uw_s(cols[i], 0, 0, fminf(t->radius, uw_px(ui, 2)));
                            dyn_ui_open(ui, 0, &bl, &bs);
                            dyn_ui_close(ui);
                        }
                        dyn_ui_close(ui);
                    }
                    dyn_ui_close(ui);
                }
                dyn_ui_close(ui);
            } else {
                for (i = 0; i < nseries; i++) {
                    const double* v = series[i].values;
                    int cnt = series[i].count;
                    if (cnt < 1)
                        continue;
                    if (type == DYN_UI_CHART_SCATTER) {
                        if (has_pbox) {
                            float pad_x = t->border_w + uw_px(ui, 4);
                            float pad_y = t->border_w + uw_px(ui, 6);
                            float iw = pbox.w - 2 * pad_x, ih = pbox.h - 2 * pad_y;
                            if (iw > 0 && ih > 0) {
                                int lim = cnt <= 512 ? cnt : 512;
                                float mr = uw_px(ui, 3);
                                for (k = 0; k < lim; k++) {
                                    int idx = cnt <= 512 ? k : (int)((int64_t)k * (cnt - 1) / (lim - 1));
                                    float fx = cnt > 1 ? (float)idx / (float)(cnt - 1) : 0.5f;
                                    float fy = 1.0f - uw_frac(v[idx], lo, hi);
                                    uw_draw_circle_tris(ui, pad_x + fx * iw, pad_y + fy * ih, mr, 10, cols[i]);
                                }
                            }
                        }
                        continue;
                    }
                    if (cnt < 2)
                        continue;
                    if (type == DYN_UI_CHART_AREA && has_pbox) {
                        float pad_x = t->border_w + uw_px(ui, 4);
                        float pad_y = t->border_w + uw_px(ui, 6);
                        float iw = pbox.w - 2 * pad_x, ih = pbox.h - 2 * pad_y;
                        if (iw > 0 && ih > 0) {
                            int lim = cnt <= 256 ? cnt : 256;
                            dyn_ui_vertex av[256 * 6];
                            uint32_t an = 0;
                            float inv = 1.0f / (float)(lim - 1);
                            float px0 = pad_x, py0 = pad_y + (1.0f - uw_frac(v[0], lo, hi)) * ih;
                            float base_y = pad_y + ih;
                            for (k = 1; k < lim; k++) {
                                int idx = cnt <= 256 ? k : (int)((int64_t)k * (cnt - 1) / (lim - 1));
                                float px1 = pad_x + (float)k * inv * iw;
                                float py1 = pad_y + (1.0f - uw_frac(v[idx], lo, hi)) * ih;
                                dyn_ui_vertex* q = av + an;
                                q[0].x = px0, q[0].y = py0;
                                q[1].x = px1, q[1].y = py1;
                                q[2].x = px1, q[2].y = base_y;
                                q[3].x = px0, q[3].y = py0;
                                q[4].x = px1, q[4].y = base_y;
                                q[5].x = px0, q[5].y = base_y;
                                an += 6;
                                px0 = px1;
                                py0 = py1;
                            }
                            if (an)
                                dyn_ui_triangles(ui, av, an, uw_with_alpha(cols[i], 48));
                        }
                    }
                    if (cnt <= 2048) {
                        dyn_ui_vertex* pts = ui_polyline_points(ui, (uint32_t)cnt, cols[i], 1.75f * ui->scale);
                        float inv = 1.0f / (float)(cnt - 1);
                        if (pts)
                            for (k = 0; k < cnt; k++) {
                                pts[k].x = ui_finite((float)k * inv, 0, 1);
                                pts[k].y = ui_finite(1.0f - uw_frac(v[k], lo, hi), 0, 1);
                            }
                    } else {
                        int buckets = has_pbox && pbox.w > 16 ? (int)ceilf(pbox.w) * 2 : 1024;
                        if (buckets < 512)
                            buckets = 512;
                        if (buckets > 2048)
                            buckets = 2048;
                        {
                            uint32_t max_pts = (uint32_t)buckets * 2 + 2;
                            dyn_ui_vertex* pts = ui_polyline_points(ui, max_pts, cols[i], 1.75f * ui->scale);
                            if (pts) {
                                float inv = 1.0f / (float)(cnt - 1);
                                uint32_t out_n = 0;
                                int b;
                                pts[out_n].x = 0, pts[out_n].y = ui_finite(1.0f - uw_frac(v[0], lo, hi), 0, 1), out_n++;
                                for (b = 0; b < buckets; b++) {
                                    int s0 = (int)((int64_t)b * cnt / buckets), s1 = (int)((int64_t)(b + 1) * cnt / buckets);
                                    int min_i = s0, max_i = s0, j;
                                    double min_v = v[s0], max_v = v[s0];
                                    for (j = s0 + 1; j < s1; j++) {
                                        double x = v[j];
                                        if (!isfinite(x))
                                            continue;
                                        if (!isfinite(min_v) || x < min_v)
                                            min_v = x, min_i = j;
                                        if (!isfinite(max_v) || x > max_v)
                                            max_v = x, max_i = j;
                                    }
                                    if (min_i == max_i) {
                                        pts[out_n].x = ui_finite((float)min_i * inv, 0, 1), pts[out_n].y = ui_finite(1.0f - uw_frac(min_v, lo, hi), 0, 1), out_n++;
                                    } else if (min_i < max_i) {
                                        pts[out_n].x = ui_finite((float)min_i * inv, 0, 1), pts[out_n].y = ui_finite(1.0f - uw_frac(min_v, lo, hi), 0, 1), out_n++;
                                        pts[out_n].x = ui_finite((float)max_i * inv, 0, 1), pts[out_n].y = ui_finite(1.0f - uw_frac(max_v, lo, hi), 0, 1), out_n++;
                                    } else {
                                        pts[out_n].x = ui_finite((float)max_i * inv, 0, 1), pts[out_n].y = ui_finite(1.0f - uw_frac(max_v, lo, hi), 0, 1), out_n++;
                                        pts[out_n].x = ui_finite((float)min_i * inv, 0, 1), pts[out_n].y = ui_finite(1.0f - uw_frac(min_v, lo, hi), 0, 1), out_n++;
                                    }
                                }
                                pts[out_n].x = 1, pts[out_n].y = ui_finite(1.0f - uw_frac(v[cnt - 1], lo, hi), 0, 1), out_n++;
                                ui_el_at(ui, (int32_t)(ui->els.n - 1))->tri_count = out_n;
                                ui->tris.n -= (size_t)(max_pts - out_n);
                            }
                        }
                    }
                }
            }
            if (show_hover && (pbits & DYN_UI_HOT) && has_pbox && max_cnt >= 1) {
                float pad_x = t->border_w + uw_px(ui, 4);
                float pad_y = t->border_w + uw_px(ui, 6);
                float iw = pbox.w - 2 * pad_x, ih = pbox.h - 2 * pad_y;
                int eff_cnt = (type == DYN_UI_CHART_BAR && max_cnt > 256) ? 256 : max_cnt;
                if (iw > 0 && ih > 0) {
                    float rel = (ui->ptr.x - (pbox.x + pad_x)) / iw;
                    if (rel < 0)
                        rel = 0;
                    if (rel > 1)
                        rel = 1;
                    hover_idx = eff_cnt > 1 ? (int)lroundf(rel * (float)(eff_cnt - 1)) : 0;
                    hover_x = pad_x + (eff_cnt > 1 ? (float)hover_idx / (float)(eff_cnt - 1) : 0.5f) * iw;
                    uw_float_rect(ui, roundf(hover_x), pad_y, uw_hair(ui), ih, uw_with_alpha(t->text_dim, 160), 0);
                    for (i = 0; i < nseries; i++)
                        if (hover_idx < series[i].count) {
                            float fy = 1.0f - uw_frac(series[i].values[hover_idx], lo, hi);
                            uw_draw_circle_tris(ui, hover_x, pad_y + fy * ih, uw_px(ui, 3.5f), 12, cols[i]);
                        }
                }
            }
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    if (hover_idx >= 0 && has_pbox) {
        dyn_ui_layout tip = uw_l(UW_FIT, UW_FIT);
        dyn_ui_style ts = uw_s(t->tooltip, t->border, t->border_w, t->radius);
        char hdr[32];
        ts.shadow = uw_px(ui, 8);
        tip.floating = DYN_UI_FLOAT_SAFE;
        tip.float_x = pbox.x + hover_x + uw_px(ui, 10);
        tip.float_y = pbox.y + uw_px(ui, 8);
        tip.z = UW_Z_TOOLTIP;
        tip.dir = DYN_UI_COLUMN;
        tip.gap = uw_px(ui, 2);
        uw_pad(&tip, t->pad_x, t->pad_y);
        dyn_ui_open(ui, 0, &tip, &ts);
        snprintf(hdr, sizeof(hdr), "#%d", hover_idx);
        uw_text(ui, hdr, strlen(hdr), t->text_dim);
        for (i = 0; i < nseries; i++) {
            if (hover_idx >= series[i].count)
                continue;
            char valb[48];
            dyn_ui_layout lr = uw_l(UW_FIT, UW_FIT);
            float dz = uw_px(ui, 6);
            dyn_ui_layout dl = uw_l(UW_FIXED(dz), UW_FIXED(dz));
            dyn_ui_style ds = uw_s(cols[i], 0, 0, dz * 0.5f);
            valb[0] = ':';
            valb[1] = ' ';
            {
                size_t vn = uw_fmt(valb + 2, sizeof(valb) - 2, series[i].values[hover_idx], 2);
                valb[2 + vn] = 0;
            }
            lr.dir = DYN_UI_ROW;
            lr.gap = uw_px(ui, 4);
            lr.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &lr, NULL);
            dyn_ui_open(ui, 0, &dl, &ds);
            dyn_ui_close(ui);
            uw_text(ui, series[i].name, series[i].name_n, t->text_dim);
            uw_text(ui, valb, strlen(valb), t->text);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    (void)lh;
}

double dyn_ui_w_gauge(dyn_ui_t* ui, const char* s, size_t n, double v, double lo, double hi, const char* unit, size_t un, float size, float thickness,
    uint32_t color, double warn_at, int has_warn, double err_at, int has_err, int dec, int interactive)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    float sz = size > 0 ? size : uw_px(ui, 110);
    float th = thickness > 0 ? thickness : uw_px(ui, roundf(sz / ui->scale * 0.11f));
    double out = isfinite(v) ? v : lo;
    uint32_t bits = interactive ? dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE | DYN_UI_DRAG_Y) : 0;
    float frac, r_out = sz * 0.5f - uw_px(ui, 2), r_in = r_out - th;
    float a_start = 2.35619449f, a_sweep = 4.71238898f;
    uint32_t col = color ? color : t->accent;
    dyn_ui_layout col_l = uw_l(UW_FIXED(sz), UW_FIT);
    if (r_in < uw_px(ui, 4))
        r_in = uw_px(ui, 4);
    if (interactive) {
        uw_drag_state* d = dyn_ui_state(ui, uw_sub(id, 42), sizeof(uw_drag_state), NULL);
        if (d && (bits & DYN_UI_PRESSED)) {
            d->x = ui->ptr.y;
            d->v = out;
        }
        if (d && (bits & DYN_UI_ACTIVE) && !(bits & DYN_UI_PRESSED)) {
            double delta = (double)(d->x - ui->ptr.y) / (double)fmaxf(sz, 1.0f) * (hi - lo);
            out = d->v + delta;
        }
        if (ui->focus == id) {
            int dir = ui->fin.key_hit[DYN_UI_KEY_RIGHT] + ui->fin.key_hit[DYN_UI_KEY_UP] - ui->fin.key_hit[DYN_UI_KEY_LEFT] - ui->fin.key_hit[DYN_UI_KEY_DOWN];
            if (dir)
                out += (double)dir * (hi - lo) * 0.02;
        }
        if (!isfinite(out) || out < lo)
            out = lo;
        if (out > hi)
            out = hi;
    }
    if (has_err && out >= err_at)
        col = t->error;
    else if (has_warn && out >= warn_at)
        col = t->warning;
    frac = uw_frac(out, lo, hi);
    col_l.dir = DYN_UI_COLUMN;
    col_l.align_x = DYN_UI_CENTER;
    col_l.gap = uw_px(ui, 2);
    dyn_ui_open(ui, 0, &col_l, NULL);
    {
        dyn_ui_layout dial = uw_l(UW_FIXED(sz), UW_FIXED(sz));
        dyn_ui_style ds = uw_s(0, ui->focus == id && ui->focus_visible ? t->accent : 0, t->border_w, sz * 0.5f);
        char num[48];
        size_t num_n;
        float val_px = ui_finite(uw_px(ui, roundf(fmaxf(t->font_px, sz * 0.19f) / ui->scale)), 1.0f, 512.0f);
        dial.dir = DYN_UI_COLUMN;
        dial.align_x = dial.align_y = DYN_UI_CENTER;
        dial.interactive = (uint8_t)interactive;
        dyn_ui_open(ui, id, &dial, &ds);
        uw_draw_arc_tris(ui, sz * 0.5f, sz * 0.5f, r_in, r_out, a_start, a_start + a_sweep, 36, t->button);
        if (frac > 0.001f)
            uw_draw_arc_tris(ui, sz * 0.5f, sz * 0.5f, r_in, r_out, a_start, a_start + a_sweep * frac, (int)fmaxf(4, ceilf(36.0f * frac)), col);
        num_n = uw_fmt(num, sizeof(num), out, dec);
        dyn_ui_text(ui, 0, num, num_n, uw_font(ui, val_px), val_px, t->text, 0, DYN_UI_CENTER);
        if (un)
            uw_text(ui, unit, un, t->text_dim);
        dyn_ui_close(ui);
    }
    if (uw_shown(s, n))
        uw_label_fit(ui, s, uw_shown(s, n), t->text_dim);
    dyn_ui_close(ui);
    return out;
}

typedef struct {
    float h, s, v;
    int init;
} uw_cp_st;

static uint32_t uw_cp_hue_image(dyn_ui_t* ui)
{
    struct uw_state* w = uw_get(ui);
    uint8_t px[128 * 4];
    int x;
    if (!w)
        return 0;
    if (w->cp_hue_img)
        return w->cp_hue_img;
    for (x = 0; x < 128; x++) {
        uint8_t r, g, b;
        uw_hsv_to_rgb((float)x * (360.0f / 127.0f), 1.0f, 1.0f, &r, &g, &b);
        px[x * 4] = r;
        px[x * 4 + 1] = g;
        px[x * 4 + 2] = b;
        px[x * 4 + 3] = 255;
    }
    {
        int h = ui_image_add_ex(ui, 128, 1, px, 1);
        if (h > 0)
            w->cp_hue_img = (uint32_t)h;
    }
    return w->cp_hue_img;
}

static uint32_t uw_cp_sv_image(dyn_ui_t* ui, float hue)
{
    struct uw_state* w = uw_get(ui);
    int hq = ((int)lroundf(hue * 2.0f)) % 720;
    int i, slot = -1;
    uint64_t oldest = (uint64_t)-1;
    uint8_t px[32 * 32 * 4];
    int x, y;
    if (!w)
        return 0;
    if (hq < 0)
        hq += 720;
    for (i = 0; i < 16; i++) {
        if (w->cp_sv[i].img && w->cp_sv[i].hue_q == hq) {
            w->cp_sv[i].used = ui->frame;
            return w->cp_sv[i].img;
        }
        if (!w->cp_sv[i].img && slot < 0) {
            slot = i;
            oldest = 0;
        } else if (w->cp_sv[i].img && w->cp_sv[i].used != ui->frame && w->cp_sv[i].used < oldest) {
            oldest = w->cp_sv[i].used;
            slot = i;
        }
    }
    if (slot < 0)
        return 0;
    for (y = 0; y < 32; y++) {
        float vv = 1.0f - (float)y * (1.0f / 31.0f);
        for (x = 0; x < 32; x++) {
            float ss = (float)x * (1.0f / 31.0f);
            uint8_t r, g, b;
            size_t o = ((size_t)y * 32 + (size_t)x) * 4;
            uw_hsv_to_rgb((float)hq * 0.5f, ss, vv, &r, &g, &b);
            px[o] = r;
            px[o + 1] = g;
            px[o + 2] = b;
            px[o + 3] = 255;
        }
    }
    if (w->cp_sv[slot].img) {
        ui_image_update_internal(ui, w->cp_sv[slot].img, px);
    } else {
        int h = ui_image_add_ex(ui, 32, 32, px, 1);
        w->cp_sv[slot].img = h > 0 ? (uint32_t)h : 0;
    }
    w->cp_sv[slot].hue_q = hq;
    w->cp_sv[slot].used = ui->frame;
    return w->cp_sv[slot].img;
}

static int uw_parse_hex_rgba(const char* s, size_t n, int allow_alpha, uint32_t* out, uint32_t fallback_a)
{
    size_t i = 0;
    uint32_t v = 0;
    if (i < n && s[i] == '#')
        i++;
    if (n - i != 6 && !(allow_alpha && n - i == 8))
        return 0;
    for (; i < n; i++) {
        char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9')
            d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (uint32_t)(c - 'A' + 10);
        else
            return 0;
        v = (v << 4) | d;
    }
    if ((n > 0 && s[0] == '#' ? n - 1 : n) == 6)
        *out = (v << 8) | (fallback_a & 0xFFu);
    else
        *out = v;
    return 1;
}

uint32_t dyn_ui_w_color_picker(dyn_ui_t* ui, const char* s, size_t n, uint32_t rgba, int alpha, const uint32_t* swatches, int nswatches, float width)
{
    static const uint32_t def_swatches[8] = {
        0x3D7EFFFFu, 0x2EA043FFu, 0xD29922FFu, 0xF85149FFu,
        0xA371F7FFu, 0x2DD4BFFFu, 0xF472B6FFu, 0xFB923CFFu
    };
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n), sv_id = uw_sub(id, 51), hue_id = uw_sub(id, 52), alp_id = uw_sub(id, 53);
    int fresh = 0, k;
    uw_cp_st* st = dyn_ui_state(ui, uw_sub(id, 50), sizeof(uw_cp_st), &fresh);
    float wbox = width > 0 ? width : uw_px(ui, 220);
    float sv_h = uw_px(ui, roundf(wbox / ui->scale * 0.6f)), bar_h = uw_px(ui, 14);
    uint8_t cur_a = (uint8_t)(rgba & 0xFFu);
    uint32_t out = rgba;
    dyn_ui_layout col = uw_l(UW_FIXED(wbox), UW_FIT);
    if (!st)
        return rgba;
    if (fresh || !st->init) {
        st->h = 0;
        uw_rgb_to_hsv(rgba, &st->h, &st->s, &st->v);
        st->init = 1;
    } else {
        uint8_t er, eg, eb;
        uw_hsv_to_rgb(st->h, st->s, st->v, &er, &eg, &eb);
        if ((((uint32_t)er << 24) | ((uint32_t)eg << 16) | ((uint32_t)eb << 8)) != (rgba & 0xFFFFFF00u))
            uw_rgb_to_hsv(rgba, &st->h, &st->s, &st->v);
    }
    col.dir = DYN_UI_COLUMN;
    col.gap = t->spacing;
    dyn_ui_push_id(ui, id);
    dyn_ui_open(ui, id, &col, NULL);
    if (uw_shown(s, n))
        uw_label_fit(ui, s, uw_shown(s, n), t->text_dim);
    {
        uint32_t sv_bits = dyn_ui_interact(ui, sv_id, DYN_UI_DRAG_X | DYN_UI_DRAG_Y);
        dyn_ui_rect box;
        uint32_t sv_img;
        dyn_ui_layout svl = uw_l(UW_GROW(1), UW_FIXED(sv_h));
        dyn_ui_style svs = uw_s(0, t->border, t->border_w, t->radius);
        if ((sv_bits & (DYN_UI_PRESSED | DYN_UI_ACTIVE)) && dyn_ui_box(ui, sv_id, &box) && box.w > 2 && box.h > 2) {
            st->s = ui_finite((ui->ptr.x - box.x) / box.w, 0, 1);
            st->v = ui_finite(1.0f - (ui->ptr.y - box.y) / box.h, 0, 1);
            {
                uint8_t r, g, b;
                uw_hsv_to_rgb(st->h, st->s, st->v, &r, &g, &b);
                out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | cur_a;
            }
        }
        sv_img = uw_cp_sv_image(ui, st->h);
        svl.interactive = 1;
        svl.clip_x = svl.clip_y = DYN_UI_CLIP_ONLY;
        dyn_ui_open(ui, sv_id, &svl, &svs);
        if (sv_img) {
            dyn_ui_layout il = uw_l(UW_GROW(1), UW_GROW(1));
            ui_image_el_ex(ui, 0, sv_img, &il, 0xFFFFFFFFu, t->radius, 1);
        }
        {
            float bw = dyn_ui_box(ui, sv_id, &box) ? box.w : wbox;
            float bh = dyn_ui_box(ui, sv_id, &box) ? box.h : sv_h;
            float cx = st->s * bw, cy = (1.0f - st->v) * bh, cr = uw_px(ui, 5);
            uw_draw_arc_tris(ui, cx, cy, cr, cr + uw_px(ui, 1.5f), 0, 6.283185307f, 16, 0x000000CCu);
            uw_draw_arc_tris(ui, cx, cy, cr - uw_px(ui, 1.2f), cr, 0, 6.283185307f, 16, 0xFFFFFFFFu);
        }
        dyn_ui_close(ui);
    }
    {
        uint32_t hb = dyn_ui_interact(ui, hue_id, DYN_UI_DRAG_X);
        dyn_ui_rect box;
        uint32_t himg = uw_cp_hue_image(ui);
        dyn_ui_layout hl = uw_l(UW_GROW(1), UW_FIXED(bar_h));
        dyn_ui_style hs = uw_s(0, t->border, t->border_w, t->radius > 0 ? bar_h * 0.5f : 0);
        if ((hb & (DYN_UI_PRESSED | DYN_UI_ACTIVE)) && dyn_ui_box(ui, hue_id, &box) && box.w > 2) {
            st->h = ui_finite((ui->ptr.x - box.x) / box.w, 0, 1) * 359.5f;
            {
                uint8_t r, g, b;
                uw_hsv_to_rgb(st->h, st->s, st->v, &r, &g, &b);
                out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | cur_a;
            }
        }
        hl.interactive = 1;
        dyn_ui_open(ui, hue_id, &hl, &hs);
        if (himg) {
            dyn_ui_layout il = uw_l(UW_GROW(1), UW_GROW(1));
            ui_image_el_ex(ui, 0, himg, &il, 0xFFFFFFFFu, t->radius > 0 ? bar_h * 0.5f : 0, 1);
        }
        {
            float bw = dyn_ui_box(ui, hue_id, &box) ? box.w : wbox;
            float tw = uw_px(ui, 6), span = bw > tw ? bw - tw : 0;
            float tx = ui_finite((st->h / 360.0f) * span, 0, span);
            uw_float_rect(ui, tx, 0, tw, bar_h, 0xFFFFFFFFu, t->radius > 0 ? uw_px(ui, 2) : 0);
        }
        dyn_ui_close(ui);
    }
    if (alpha) {
        uint32_t ab = dyn_ui_interact(ui, alp_id, DYN_UI_DRAG_X);
        dyn_ui_rect box;
        dyn_ui_layout al = uw_l(UW_GROW(1), UW_FIXED(bar_h));
        dyn_ui_style as = uw_s(t->frame, t->border, t->border_w, t->radius > 0 ? bar_h * 0.5f : 0);
        if ((ab & (DYN_UI_PRESSED | DYN_UI_ACTIVE)) && dyn_ui_box(ui, alp_id, &box) && box.w > 2) {
            cur_a = (uint8_t)lroundf(ui_finite((ui->ptr.x - box.x) / box.w, 0, 1) * 255.0f);
            out = (out & 0xFFFFFF00u) | cur_a;
        }
        al.interactive = 1;
        dyn_ui_open(ui, alp_id, &al, &as);
        {
            float af = (float)cur_a * (1.0f / 255.0f);
            if (af > 0) {
                dyn_ui_layout fl = uw_l(UW_PCT(af), UW_GROW(1));
                dyn_ui_style fs = uw_s(out | 0xFFu, 0, 0, t->radius > 0 ? bar_h * 0.5f : 0);
                dyn_ui_open(ui, 0, &fl, &fs);
                dyn_ui_close(ui);
            }
        }
        dyn_ui_close(ui);
    }
    {
        dyn_ui_layout hr = uw_l(UW_GROW(1), UW_FIT);
        float fh = uw_fh(ui);
        float sww = uw_px(ui, roundf(fh / ui->scale * 1.5f));
        dyn_ui_layout swl = uw_l(UW_FIXED(sww), UW_FIXED(fh));
        dyn_ui_style sws = uw_s(out, t->border, t->border_w, t->radius);
        char hex[10];
        size_t hn_out = 0;
        int ev = 0;
        const char* edited;
        hr.dir = DYN_UI_ROW;
        hr.gap = t->pad_x;
        hr.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &hr, NULL);
        dyn_ui_open(ui, 0, &swl, &sws);
        dyn_ui_close(ui);
        if (alpha)
            snprintf(hex, sizeof(hex), "#%08X", out);
        else
            snprintf(hex, sizeof(hex), "#%06X", out >> 8);
        edited = uw_edit(ui, "##\x01h", 4, hex, strlen(hex), 0, alpha ? 9 : 7, NULL, 0, 1, fmaxf(uw_px(ui, 32), wbox - sww - t->pad_x), &hn_out, &ev, 0);
        if (ev & DYN_UI_EDIT_CHANGED) {
            uint32_t parsed = out;
            if (uw_parse_hex_rgba(edited, hn_out, alpha, &parsed, cur_a)) {
                out = parsed;
                uw_rgb_to_hsv(out, &st->h, &st->s, &st->v);
            }
        }
        dyn_ui_close(ui);
    }
    {
        const uint32_t* sw = swatches && nswatches > 0 ? swatches : def_swatches;
        int nsw = swatches && nswatches > 0 ? nswatches : 8;
        float swz = uw_px(ui, 18);
        dyn_ui_layout wr = uw_l(UW_GROW(1), UW_FIT);
        wr.dir = DYN_UI_ROW;
        wr.wrap = 1;
        wr.gap = uw_px(ui, 4);
        dyn_ui_open(ui, 0, &wr, NULL);
        for (k = 0; k < nsw && k < 32; k++) {
            dyn_ui_id sid = uw_sub(id, 0x100u + (uint32_t)k);
            uint32_t sb = dyn_ui_interact(ui, sid, 0);
            int cur = (sw[k] & (alpha ? 0xFFFFFFFFu : 0xFFFFFF00u)) == (out & (alpha ? 0xFFFFFFFFu : 0xFFFFFF00u));
            dyn_ui_layout sl = uw_l(UW_FIXED(swz), UW_FIXED(swz));
            dyn_ui_style ss = uw_s(sw[k], cur ? t->on_accent : t->border, cur ? fmaxf(t->border_w, uw_px(ui, 2)) : t->border_w, t->radius > 0 ? uw_px(ui, 3) : 0);
            sl.interactive = 1;
            dyn_ui_open(ui, sid, &sl, &ss);
            dyn_ui_close(ui);
            if (uw_commit(ui, sb)) {
                out = alpha ? sw[k] : (sw[k] & 0xFFFFFF00u) | cur_a;
                uw_rgb_to_hsv(out, &st->h, &st->s, &st->v);
            }
        }
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    dyn_ui_pop_id(ui);
    ui->last_id = id;
    return out;
}

typedef struct {
    int hi, was_open;
    char q[128];
    int qn;
} uw_ms_st;

int dyn_ui_w_multi_select(dyn_ui_t* ui, const char* s, size_t n, const char* const* items, const size_t* lens, int count, uint8_t* sel_bits,
    const char* placeholder, size_t pn, int search, float width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n), pid = uw_sub(id, 61);
    uint32_t bits = dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
    float lh = uw_lh(ui), wbox = width > 0 ? width : roundf(14 * lh);
    int k, depth = uw_popup_depth(ui), open, fresh = 0, changed = 0, nsel = 0;
    uw_ms_st* ms = dyn_ui_state(ui, uw_sub(id, 62), sizeof(uw_ms_st), &fresh);
    dyn_ui_layout row = uw_l(UW_FIT, UW_FIT), bl;
    dyn_ui_style bs = uw_s(uw_fill(bits, t->button, t->button_hot, t->button_active), uw_border(ui, id), t->border_w, t->radius);
    char summary[96];
    size_t sum_n = 0;
    if (!ms)
        return 0;
    if (fresh)
        ms->hi = -1;
    for (k = 0; k < count; k++)
        if (sel_bits[k])
            nsel++;
    if (nsel == 0) {
        if (pn) {
            sum_n = pn < sizeof(summary) - 1 ? pn : sizeof(summary) - 1;
            memcpy(summary, placeholder, sum_n);
            summary[sum_n] = 0;
        } else {
            snprintf(summary, sizeof(summary), "Select...");
            sum_n = strlen(summary);
        }
    } else if (nsel <= 2) {
        for (k = 0; k < count; k++) {
            if (!sel_bits[k])
                continue;
            if (sum_n > 0 && sum_n + 2 < sizeof(summary)) {
                summary[sum_n++] = ',';
                summary[sum_n++] = ' ';
            }
            {
                size_t room = sizeof(summary) - 1 - sum_n;
                size_t cp = lens[k] < room ? lens[k] : room;
                while (cp > 0 && cp < lens[k] && ((unsigned char)items[k][cp] & 0xC0) == 0x80)
                    cp--;
                memcpy(summary + sum_n, items[k], cp);
                sum_n += cp;
            }
        }
        summary[sum_n] = 0;
    } else {
        snprintf(summary, sizeof(summary), "%d selected", nsel);
        sum_n = strlen(summary);
    }
    open = dyn_ui_popup_level(ui, pid) >= 0;
    if (uw_commit(ui, bits)) {
        if (!dyn_ui_popup_was_open(ui, pid))
            dyn_ui_open_popup(ui, pid, depth);
    } else if (ui->focus == id && ui->focus_visible && ui->fin.key_hit[DYN_UI_KEY_RETURN]) {
        if (open)
            dyn_ui_close_popups(ui, depth);
        else
            dyn_ui_open_popup(ui, pid, depth);
    }
    open = dyn_ui_popup_level(ui, pid) >= 0;
    if (open && !ms->was_open) {
        ms->hi = count > 0 ? 0 : -1;
        ms->qn = 0;
    }
    ms->was_open = open;
    row.dir = DYN_UI_ROW;
    row.gap = t->pad_x;
    row.align_y = DYN_UI_CENTER;
    dyn_ui_open(ui, 0, &row, NULL);
    bl = uw_l(UW_FIXED(wbox), UW_FIXED(uw_fh(ui)));
    bl.dir = DYN_UI_ROW;
    bl.align_y = DYN_UI_CENTER;
    bl.interactive = 1;
    uw_pad(&bl, t->pad_x, 0);
    bl.gap = t->pad_x;
    dyn_ui_open(ui, id, &bl, &bs);
    uw_label_fit(ui, summary, sum_n, nsel ? t->text : t->text_dim);
    uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED(1)), 0);
    uw_arrow(ui, open ? 1 : 0, t->text_dim);
    if (open) {
        dyn_ui_layout pl = uw_l(UW_FIXED(wbox), UW_FIT);
        int ferr = ui->w ? ui->w->field_error : 0;
        pl.floating = DYN_UI_FLOAT_POPUP;
        pl.anchor = DYN_UI_ANCHOR_BOTTOM_LEFT;
        if (count > 10) {
            pl.h = UW_FIXED(10 * (lh + uw_px(ui, 6)) + uw_fh(ui) + (search ? uw_fh(ui) : 0) + 2 * t->border_w);
            pl.clip_y = 1;
        }
        uw_popup_open_box(ui, pid, &pl, depth);
        if (ui->w)
            ui->w->field_error = 0;
        if (search) {
            size_t qn = 0;
            int ev = 0;
            const char* q;
            dyn_ui_push_id(ui, pid);
            q = uw_edit(ui, "##\x01ms", 5, ms->q, (size_t)ms->qn, UW_EDIT_KEYLIST, (int)sizeof(ms->q) - 1, "Filter...", 9, 1,
                fmaxf(uw_px(ui, 32), wbox - 2 * t->border_w), &qn, &ev, 0);
            dyn_ui_pop_id(ui);
            if (qn >= sizeof(ms->q))
                qn = sizeof(ms->q) - 1;
            if (q != ms->q)
                memmove(ms->q, q, qn);
            ms->qn = (int)qn;
        }
        {
            dyn_ui_layout act = uw_l(UW_GROW(1), UW_FIT);
            act.dir = DYN_UI_ROW;
            act.gap = t->pad_x;
            uw_pad(&act, t->pad_x, uw_px(ui, 2));
            dyn_ui_open(ui, 0, &act, NULL);
            dyn_ui_push_id(ui, pid);
            if (dyn_ui_w_link(ui, "All", 3)) {
                for (k = 0; k < count; k++)
                    if (!sel_bits[k]) {
                        sel_bits[k] = 1;
                        changed = 1;
                    }
            }
            if (dyn_ui_w_link(ui, "Clear", 5)) {
                for (k = 0; k < count; k++)
                    if (sel_bits[k]) {
                        sel_bits[k] = 0;
                        changed = 1;
                    }
            }
            dyn_ui_pop_id(ui);
            dyn_ui_close(ui);
        }
        {
            int vis_s[64], *vis_idx = vis_s, nvis = 0, vi;
            if (count > 64) {
                vis_idx = malloc((size_t)count * sizeof(int));
                if (!vis_idx)
                    vis_idx = vis_s;
            }
            for (k = 0; k < count; k++) {
                if (search && ms->qn > 0 && !uw_match(items[k], lens[k], ms->q, (size_t)ms->qn))
                    continue;
                if (vis_idx != vis_s || nvis < 64)
                    vis_idx[nvis++] = k;
            }
            if (ms->hi >= nvis)
                ms->hi = nvis - 1;
            if (ms->hi < 0 && nvis > 0)
                ms->hi = 0;
            if (nvis > 0) {
                if (ui->fin.key_hit[DYN_UI_KEY_DOWN])
                    ms->hi = (ms->hi + 1) % nvis;
                if (ui->fin.key_hit[DYN_UI_KEY_UP])
                    ms->hi = (ms->hi + nvis - 1) % nvis;
                if (ui->fin.key_hit[DYN_UI_KEY_RETURN] || (!search && ui->fin.key_hit[DYN_UI_KEY_SPACE])) {
                    int ti = vis_idx[ms->hi];
                    sel_bits[ti] = !sel_bits[ti];
                    changed = 1;
                }
            }
            for (vi = 0; vi < nvis; vi++) {
                dyn_ui_id iid;
                uint32_t ib;
                dyn_ui_layout il = uw_l(UW_GROW(1), UW_FIT);
                dyn_ui_style is;
                float cz = roundf(lh * 0.85f), cin = floorf(cz * 0.25f);
                dyn_ui_layout cl = uw_l(UW_FIXED(cz), UW_FIXED(cz));
                dyn_ui_style cs;
                k = vis_idx[vi];
                iid = uw_sub(pid, (uint32_t)k);
                cs = uw_s(sel_bits[k] ? t->accent : t->frame, t->border, t->border_w, fminf(t->radius, floorf(cz * 0.25f)));
                ib = dyn_ui_interact(ui, iid, 0);
                is = uw_s(vi == ms->hi ? t->selection : (ib & DYN_UI_HOT) ? t->button_hot
                                                                          : 0,
                    0, 0, 0);
                il.dir = DYN_UI_ROW;
                il.gap = t->pad_x;
                il.align_y = DYN_UI_CENTER;
                il.h.min = t->min_target;
                il.clip_x = DYN_UI_CLIP_ONLY;
                il.interactive = 1;
                uw_pad(&il, t->pad_x, uw_px(ui, 3));
                dyn_ui_open(ui, iid, &il, &is);
                uw_pad(&cl, cin, cin);
                dyn_ui_open(ui, 0, &cl, &cs);
                if (sel_bits[k])
                    uw_rect(ui, uw_l(UW_GROW(1), UW_GROW(1)), t->on_accent);
                dyn_ui_close(ui);
                uw_label_fit(ui, items[k], lens[k], t->text);
                dyn_ui_close(ui);
                if (ib & DYN_UI_HOT)
                    ms->hi = vi;
                if (ib & DYN_UI_CLICKED) {
                    sel_bits[k] = !sel_bits[k];
                    changed = 1;
                }
            }
            if (vis_idx != vis_s)
                free(vis_idx);
        }
        dyn_ui_close(ui);
        if (ui->w)
            ui->w->field_error = ferr;
        uw_set_popup_depth(ui, depth);
    }
    dyn_ui_close(ui);
    if (uw_shown(s, n))
        uw_text(ui, s, uw_shown(s, n), t->text_dim);
    dyn_ui_close(ui);
    uw_items(ui, id, pid, 0);
    return changed;
}

static int uw_fuzzy_match(const char* hay, size_t hn, const char* q, size_t qn)
{
    size_t i = 0, j = 0;
    if (qn == 0)
        return 1;
    if (uw_match(hay, hn, q, qn))
        return 2;
    for (i = 0; i < hn && j < qn; i++) {
        unsigned char a = (unsigned char)hay[i], b = (unsigned char)q[j];
        if (a >= 'A' && a <= 'Z')
            a += 32;
        if (b >= 'A' && b <= 'Z')
            b += 32;
        if (a == b)
            j++;
    }
    return j == qn ? 1 : 0;
}

typedef struct {
    int hi, was_open;
    char q[128];
    int qn;
} uw_cpal_st;

void dyn_ui_w_open_command_palette(dyn_ui_t* ui, const char* s, size_t n)
{
    dyn_ui_w_open_overlay(ui, s, n);
}

int dyn_ui_w_command_palette(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_cmd_item* items, int count, const char* placeholder, size_t pn, float width,
    int max_vis)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id pid = uw_overlay_id(s, n), qid, lid = uw_sub(pid, 72);
    int level = dyn_ui_popup_level(ui, pid), depth = uw_popup_depth(ui), picked = -1;
    uw_cpal_st* st = dyn_ui_state(ui, uw_sub(pid, 70), sizeof(uw_cpal_st), NULL);
    int matches_s[256], *matches = matches_s, nmatch = 0, mcap = 256, k, moved = 0;
    float pw = width > 0 ? width : fminf(uw_px(ui, roundf(ui->width / ui->scale * 0.72f)), uw_px(ui, 520));
    int vis = max_vis > 0 ? max_vis : 8;
    float rh = uw_fh(ui) + uw_px(ui, 4);
    if (!st)
        return -1;
    if (level < 0) {
        st->was_open = 0;
        return -1;
    }
    dyn_ui_push_id(ui, pid);
    qid = dyn_ui_id_of(ui, "##\x01cp", 5);
    dyn_ui_pop_id(ui);
    if (!st->was_open) {
        st->qn = 0;
        st->hi = 0;
        st->was_open = 1;
        ui->focus = qid;
        ui->focus_visible = 1;
    }
    if (count > 256) {
        int* mp = malloc((size_t)count * sizeof(int));
        if (mp) {
            matches = mp;
            mcap = count;
        }
    }
    {
        dyn_ui_layout sh = uw_l(UW_GROW(1), UW_GROW(1));
        dyn_ui_style shs = uw_s(t->shade, 0, 0, 0);
        dyn_ui_layout panel = uw_l(UW_FIXED(pw), UW_FIT);
        dyn_ui_style ps = uw_s(t->popup, t->border, t->border_w, t->radius);
        uint32_t sbits = dyn_ui_interact(ui, pid, 0);
        ps.shadow = uw_px(ui, 18);
        sh.floating = DYN_UI_FLOAT_ROOT;
        sh.z = UW_Z_MODAL + level;
        sh.align_x = DYN_UI_CENTER;
        sh.align_y = DYN_UI_START;
        sh.pad_l = ui->insets[0];
        sh.pad_r = ui->insets[2];
        sh.pad_t = ui->insets[1] + uw_px(ui, roundf((ui->height - ui->insets[1] - ui->insets[3]) / ui->scale * 0.12f));
        sh.pad_b = ui->insets[3];
        sh.interactive = 1;
        dyn_ui_open(ui, pid, &sh, &shs);
        panel.dir = DYN_UI_COLUMN;
        panel.gap = 0;
        panel.interactive = 1;
        dyn_ui_open(ui, uw_sub(pid, 71), &panel, &ps);
        uw_set_popup_depth(ui, level + 1);
        {
            dyn_ui_layout top = uw_l(UW_GROW(1), UW_FIT);
            size_t qn = 0;
            int ev = 0;
            const char* q;
            uw_pad(&top, t->window_pad, t->window_pad);
            dyn_ui_open(ui, 0, &top, NULL);
            dyn_ui_push_id(ui, pid);
            q = uw_edit(ui, "##\x01cp", 5, st->q, (size_t)st->qn, UW_EDIT_KEYLIST, (int)sizeof(st->q) - 1, pn ? placeholder : "Type a command...",
                pn ? pn : 17, 1, fmaxf(uw_px(ui, 40), pw - 2 * t->window_pad), &qn, &ev, 0);
            dyn_ui_pop_id(ui);
            if (qn >= sizeof(st->q))
                qn = sizeof(st->q) - 1;
            if (q != st->q)
                memmove(st->q, q, qn);
            if ((int)qn != st->qn) {
                st->qn = (int)qn;
                st->hi = 0;
                moved = 1;
            }
            dyn_ui_close(ui);
        }
        for (k = 0; k < count && nmatch < mcap; k++) {
            if (uw_fuzzy_match(items[k].label, items[k].label_n, st->q, (size_t)st->qn)
                || (items[k].cat_n && uw_fuzzy_match(items[k].cat, items[k].cat_n, st->q, (size_t)st->qn))
                || (items[k].sub_n && uw_fuzzy_match(items[k].sub, items[k].sub_n, st->q, (size_t)st->qn)))
                matches[nmatch++] = k;
        }
        if (st->hi >= nmatch)
            st->hi = nmatch - 1;
        if (st->hi < 0 && nmatch > 0)
            st->hi = 0;
        if (ui->fin.key_hit[DYN_UI_KEY_DOWN] && nmatch > 0) {
            st->hi = (st->hi + 1) % nmatch;
            moved = 1;
        }
        if (ui->fin.key_hit[DYN_UI_KEY_UP] && nmatch > 0) {
            st->hi = (st->hi + nmatch - 1) % nmatch;
            moved = 1;
        }
        if (moved && nmatch > vis && st->hi >= 0)
            uw_scroll_to_row(ui, lid, st->hi, rh, (float)vis * rh);
        if (ui->fin.key_hit[DYN_UI_KEY_RETURN] && st->hi >= 0 && st->hi < nmatch) {
            picked = matches[st->hi];
            st->was_open = 0;
            dyn_ui_close_popups(ui, level);
        }
        uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED(uw_hair(ui))), t->border);
        {
            dyn_ui_layout list = uw_l(UW_GROW(1), UW_FIT);
            int first = 0, last = nmatch;
            list.dir = DYN_UI_COLUMN;
            list.gap = 0;
            if (nmatch > vis) {
                list.h = UW_FIXED((float)vis * rh);
                list.clip_y = 1;
                uw_visible_rows(ui, lid, nmatch, rh, (float)vis * rh, &first, &last);
            }
            uw_pad(&list, uw_px(ui, 4), uw_px(ui, 4));
            dyn_ui_open(ui, lid, &list, NULL);
            if (nmatch == 0) {
                dyn_ui_layout el = uw_l(UW_GROW(1), UW_FIXED(rh));
                el.align_x = el.align_y = DYN_UI_CENTER;
                dyn_ui_open(ui, 0, &el, NULL);
                uw_text(ui, "No matching commands", 20, t->text_dim);
                dyn_ui_close(ui);
            }
            if (first > 0)
                uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED((float)first * rh)), 0);
            for (k = first; k < last; k++) {
                int idx = matches[k];
                const dyn_ui_cmd_item* it = &items[idx];
                dyn_ui_id rid = uw_sub(pid, 0x200u + (uint32_t)idx);
                uint32_t rb = dyn_ui_interact(ui, rid, 0);
                int hi = k == st->hi;
                dyn_ui_layout rl = uw_l(UW_GROW(1), UW_FIT);
                dyn_ui_style rs = uw_s(hi ? t->selection : (rb & DYN_UI_HOT) ? t->frame_hot
                                                                             : 0,
                    0, 0, t->radius);
                rl.dir = DYN_UI_ROW;
                rl.gap = t->pad_x;
                rl.align_y = DYN_UI_CENTER;
                rl.h.min = rh;
                rl.interactive = 1;
                uw_pad(&rl, t->pad_x, uw_px(ui, 4));
                dyn_ui_open(ui, rid, &rl, &rs);
                if (it->cat_n) {
                    dyn_ui_layout cl = uw_l(UW_FIT, UW_FIT);
                    dyn_ui_style cs = uw_s(t->button, 0, 0, t->radius);
                    uw_pad(&cl, uw_px(ui, 5), uw_px(ui, 1));
                    dyn_ui_open(ui, 0, &cl, &cs);
                    uw_text(ui, it->cat, it->cat_n, t->text_dim);
                    dyn_ui_close(ui);
                }
                {
                    dyn_ui_layout tx = uw_l(UW_GROW(1), UW_FIT);
                    tx.dir = DYN_UI_COLUMN;
                    tx.gap = uw_px(ui, 1);
                    dyn_ui_open(ui, 0, &tx, NULL);
                    uw_label_fit(ui, it->label, it->label_n, t->text);
                    if (it->sub_n)
                        uw_label_fit(ui, it->sub, it->sub_n, t->text_dim);
                    dyn_ui_close(ui);
                }
                if (it->sc_n) {
                    dyn_ui_layout kl = uw_l(UW_FIT, UW_FIT);
                    dyn_ui_style ks = uw_s(t->frame, t->border, t->border_w, t->radius);
                    uw_pad(&kl, uw_px(ui, 5), uw_px(ui, 1));
                    dyn_ui_open(ui, 0, &kl, &ks);
                    uw_text(ui, it->shortcut, it->sc_n, t->text_dim);
                    dyn_ui_close(ui);
                }
                dyn_ui_close(ui);
                if (rb & DYN_UI_HOT)
                    st->hi = k;
                if (rb & DYN_UI_CLICKED) {
                    picked = idx;
                    st->was_open = 0;
                    dyn_ui_close_popups(ui, level);
                }
            }
            if (last < nmatch)
                uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED((float)(nmatch - last) * rh)), 0);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
        dyn_ui_close(ui);
        uw_set_popup_depth(ui, depth);
        if (sbits & DYN_UI_PRESSED) {
            st->was_open = 0;
            dyn_ui_close_popups(ui, level);
        }
    }
    if (matches != matches_s)
        free(matches);
    ui->last_id = pid;
    return picked;
}

typedef struct {
    dyn_ui_id anchor;
} uw_pop_st;

void dyn_ui_w_open_popover(dyn_ui_t* ui, const char* s, size_t n)
{
    dyn_ui_id prev = ui->last_id;
    dyn_ui_id pid = dyn_ui_id_of(ui, s, n);
    uw_pop_st* st = dyn_ui_state(ui, uw_sub(pid, 75), sizeof(uw_pop_st), NULL);
    if (st)
        st->anchor = prev;
    dyn_ui_open_popup(ui, pid, uw_popup_depth(ui));
}

int dyn_ui_w_popover_begin(dyn_ui_t* ui, const char* s, size_t n, int placement, float width, int* depth)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id pid = dyn_ui_id_of(ui, s, n);
    int level = dyn_ui_popup_level(ui, pid);
    uw_pop_st* st = dyn_ui_state(ui, uw_sub(pid, 75), sizeof(uw_pop_st), NULL);
    dyn_ui_rect abox = { ui->ptr.x, ui->ptr.y, 0, 0 };
    dyn_ui_layout pl = uw_l(width > 0 ? UW_FIXED(width) : UW_FIT, UW_FIT);
    dyn_ui_style ps = uw_s(t->popup, t->border, t->border_w, t->radius);
    float gap = uw_px(ui, 4);
    *depth = uw_popup_depth(ui);
    if (level < 0)
        return 0;
    if (st && st->anchor)
        dyn_ui_box(ui, st->anchor, &abox);
    ps.shadow = uw_px(ui, 12);
    pl.floating = DYN_UI_FLOAT_SAFE;
    pl.z = UW_Z_POPUP + level;
    pl.dir = DYN_UI_COLUMN;
    pl.gap = t->spacing;
    pl.interactive = 1;
    uw_pad(&pl, t->window_pad, t->window_pad);
    if (placement == DYN_UI_PLACE_TOP) {
        pl.float_x = abox.x;
        pl.float_y = abox.y - gap;
        pl.anchor = DYN_UI_ANCHOR_BOTTOM_LEFT;
    } else if (placement == DYN_UI_PLACE_LEFT) {
        pl.float_x = abox.x - gap;
        pl.float_y = abox.y;
        pl.anchor = DYN_UI_ANCHOR_TOP_RIGHT;
    } else if (placement == DYN_UI_PLACE_RIGHT) {
        pl.float_x = abox.x + abox.w + gap;
        pl.float_y = abox.y;
    } else {
        pl.float_x = abox.x;
        pl.float_y = abox.y + abox.h + gap;
    }
    dyn_ui_open(ui, pid, &pl, &ps);
    uw_block_push(ui, pid);
    dyn_ui_push_id(ui, pid);
    uw_set_popup_depth(ui, level + 1);
    return 1;
}

void dyn_ui_w_popover_end(dyn_ui_t* ui, int depth)
{
    dyn_ui_pop_id(ui);
    dyn_ui_close(ui);
    uw_block_pop(ui);
    uw_set_popup_depth(ui, depth);
}

static size_t uw_code_lines(dyn_ui_t* ui, dyn_ui_id id, const char* text, size_t tn, const uint32_t** out_offs)
{
    struct uw_state* w = uw_get(ui);
    uint64_t h = ui_hash64(0xC0DE1234ull, text, tn);
    int i, slot = 0;
    uint64_t oldest = (uint64_t)-1;
    size_t nlines = 0;
    uint32_t* offs;
    if (!w) {
        *out_offs = NULL;
        return 0;
    }
    if (tn > (size_t)UINT32_MAX - 1)
        tn = (size_t)UINT32_MAX - 1;
    for (i = 0; i < 4; i++) {
        if (w->code_cache[i].id == id && w->code_cache[i].hash == h && w->code_cache[i].len == tn && w->code_cache[i].offs) {
            w->code_cache[i].used = ui->frame;
            *out_offs = w->code_cache[i].offs;
            return w->code_cache[i].count;
        }
        if (!w->code_cache[i].offs) {
            slot = i;
            oldest = 0;
        } else if (w->code_cache[i].used < oldest) {
            oldest = w->code_cache[i].used;
            slot = i;
        }
    }
    nlines = 1;
    for (size_t p = 0; p < tn; p++)
        if (text[p] == '\n')
            nlines++;
    if (nlines + 1 > w->code_cache[slot].cap) {
        size_t nc = nlines + 1;
        uint32_t* np = realloc(w->code_cache[slot].offs, nc * sizeof(uint32_t));
        if (!np) {
            *out_offs = NULL;
            return 0;
        }
        w->code_cache[slot].offs = np;
        w->code_cache[slot].cap = nc;
    }
    offs = w->code_cache[slot].offs;
    {
        size_t li = 0, p;
        offs[li++] = 0;
        for (p = 0; p < tn; p++)
            if (text[p] == '\n')
                offs[li++] = (uint32_t)(p + 1);
        offs[li] = (uint32_t)tn;
        w->code_cache[slot].id = id;
        w->code_cache[slot].hash = h;
        w->code_cache[slot].len = tn;
        w->code_cache[slot].count = nlines;
        w->code_cache[slot].used = ui->frame;
    }
    *out_offs = offs;
    return nlines;
}

int dyn_ui_w_code_view(dyn_ui_t* ui, const char* s, size_t n, const char* text, size_t tn, int visible_rows, int line_numbers, int highlight_line,
    int selected_line, int follow)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    const uint32_t* offs = NULL;
    int count = (int)uw_code_lines(ui, id, text, tn, &offs);
    int mono_font = 0;
    float mpx = roundf(t->font_px);
    float lh = dyn_ui_line_height(ui, mono_font, mpx);
    float rh = lh + uw_px(ui, 4);
    int vis = visible_rows > 0 ? visible_rows : 12;
    float view = (float)vis * rh;
    int first = 0, last = 0, k, out = selected_line;
    float gutter_w = 0;
    dyn_ui_scroll_view sv;
    dyn_ui_layout bl = uw_l(UW_GROW(1), UW_FIXED(view + 2 * t->border_w));
    dyn_ui_style bs = uw_s(t->frame, t->border, t->border_w, t->radius);
    if (lh <= 0)
        lh = uw_lh(ui), rh = lh + uw_px(ui, 4), view = (float)vis * rh;
    if (out < -1 || out >= count)
        out = -1;
    dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
    if (ui->focus == id && count > 0) {
        int d = ui->fin.key_hit[DYN_UI_KEY_DOWN] - ui->fin.key_hit[DYN_UI_KEY_UP];
        d += (ui->fin.key_hit[DYN_UI_KEY_PAGEDOWN] - ui->fin.key_hit[DYN_UI_KEY_PAGEUP]) * vis;
        if (ui->fin.key_hit[DYN_UI_KEY_HOME])
            out = 0;
        else if (ui->fin.key_hit[DYN_UI_KEY_END])
            out = count - 1;
        else if (d) {
            out = (out < 0 ? (d > 0 ? -1 : count) : out) + d;
            out = out < 0 ? 0 : out >= count ? count - 1
                                             : out;
        }
        if (d || ui->fin.key_hit[DYN_UI_KEY_HOME] || ui->fin.key_hit[DYN_UI_KEY_END])
            uw_scroll_to_row(ui, id, out, rh, view);
    }
    if (follow && dyn_ui_scroll_info(ui, id, &sv) == 0 && sv.y >= sv.content_h - sv.view_h - 1) {
        float y = (float)count * rh;
        dyn_ui_scroll(ui, id, NULL, &y);
    }
    if (line_numbers) {
        char nb[16];
        snprintf(nb, sizeof(nb), "%d", count > 99 ? count : 99);
        gutter_w = dyn_ui_text_width(ui, mono_font, mpx, nb, strlen(nb)) + 2 * t->pad_x;
    }
    uw_visible_rows(ui, id, count, rh, view, &first, &last);
    bl.dir = DYN_UI_COLUMN;
    bl.clip_x = DYN_UI_CLIP_ONLY;
    bl.clip_y = 1;
    bl.w.min = uw_px(ui, 120);
    bl.interactive = 1;
    uw_pad(&bl, t->border_w, t->border_w);
    dyn_ui_open(ui, id, &bl, &bs);
    if (first > 0)
        uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED((float)first * rh)), 0);
    for (k = first; k < last && offs; k++) {
        uint32_t a = offs[k], b = offs[k + 1];
        dyn_ui_id rid = uw_sub(id, 0x1000u + (uint32_t)k);
        uint32_t rb = dyn_ui_interact(ui, rid, 0);
        uint32_t bg = k == out ? t->selection : k == highlight_line ? uw_blend_rgba(t->frame, t->warning, 36)
            : (rb & DYN_UI_HOT)                                     ? t->frame_hot
                                                                    : 0;
        dyn_ui_layout rl = uw_l(UW_GROW(1), UW_FIXED(rh));
        dyn_ui_style rs = uw_s(bg, 0, 0, 0);
        if (b > a && text[b - 1] == '\n')
            b--;
        if (b > a && text[b - 1] == '\r')
            b--;
        rl.dir = DYN_UI_ROW;
        rl.align_y = DYN_UI_CENTER;
        rl.interactive = 1;
        dyn_ui_open(ui, rid, &rl, &rs);
        if (line_numbers) {
            char nb[16];
            dyn_ui_layout gl = uw_l(UW_FIXED(gutter_w), UW_GROW(1));
            dyn_ui_style gs = uw_s(uw_blend_rgba(t->title, bg, bg ? 120 : 0), 0, 0, 0);
            snprintf(nb, sizeof(nb), "%d", k + 1);
            gl.align_x = DYN_UI_END;
            gl.align_y = DYN_UI_CENTER;
            gl.pad_r = t->pad_x;
            dyn_ui_open(ui, 0, &gl, &gs);
            dyn_ui_text(ui, 0, nb, strlen(nb), mono_font, mpx, k == out || k == highlight_line ? t->text : t->text_dim, 0, DYN_UI_END);
            dyn_ui_close(ui);
            uw_rect(ui, uw_l(UW_FIXED(uw_hair(ui)), UW_GROW(1)), t->border);
        }
        {
            dyn_ui_layout cl = uw_l(UW_GROW(1), UW_GROW(1));
            cl.clip_x = DYN_UI_CLIP_ONLY;
            dyn_ui_open(ui, 0, &cl, NULL);
            if (b > a) {
                dyn_ui_layout tl = uw_l(UW_FIT, UW_FIT);
                tl.floating = DYN_UI_FLOAT_PARENT;
                tl.float_x = t->pad_x;
                tl.float_y = roundf((rh - lh) * 0.5f);
                dyn_ui_open(ui, 0, &tl, NULL);
                dyn_ui_text(ui, 0, text + a, b - a, mono_font, mpx, t->text, 0, DYN_UI_START);
                dyn_ui_close(ui);
            }
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
        if (uw_commit(ui, rb)) {
            out = k;
            ui->focus = id;
        }
    }
    if (last < count)
        uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED((float)(count - last) * rh)), 0);
    dyn_ui_close(ui);
    uw_items(ui, id, id, 0x1000u);
    return out;
}

int dyn_ui_w_canvas_begin(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_layout* l, const dyn_ui_style* st, dyn_ui_rect* out_box)
{
    dyn_ui_id id = uw_id(ui, s, n);
    dyn_ui_layout bl = *l;
    bl.clip_x = bl.clip_y = DYN_UI_CLIP_ONLY;
    bl.interactive = 1;
    if (dyn_ui_open(ui, id, &bl, st))
        return -1;
    uw_block_push(ui, id);
    if (!dyn_ui_box(ui, id, out_box)) {
        out_box->x = 0;
        out_box->y = 0;
        out_box->w = bl.w.kind == DYN_UI_FIXED ? bl.w.value : ui->width;
        out_box->h = bl.h.kind == DYN_UI_FIXED ? bl.h.value : uw_px(ui, 160);
    }
    return 0;
}

void dyn_ui_w_canvas_end(dyn_ui_t* ui)
{
    dyn_ui_close(ui);
    uw_block_pop(ui);
}

void dyn_ui_canvas_rect(dyn_ui_t* ui, float x, float y, float w, float h, uint32_t color, float radius)
{
    uw_float_rect(ui, x, y, w, h, color, radius);
}

void dyn_ui_canvas_stroke_rect(dyn_ui_t* ui, float x, float y, float w, float h, uint32_t color, float line_w, float radius)
{
    dyn_ui_layout l = uw_l(UW_FIXED(w > 0 ? w : 0), UW_FIXED(h > 0 ? h : 0));
    dyn_ui_style st = uw_s(0, color, line_w > 0 ? line_w : uw_hair(ui), radius);
    l.floating = DYN_UI_FLOAT_PARENT;
    l.float_x = x;
    l.float_y = y;
    dyn_ui_open(ui, 0, &l, &st);
    dyn_ui_close(ui);
}

void dyn_ui_canvas_circle(dyn_ui_t* ui, float cx, float cy, float r, uint32_t color)
{
    if (!(r > 0) || !(color & 0xFFu))
        return;
    uw_float_rect(ui, cx - r, cy - r, r * 2, r * 2, color, r);
}

void dyn_ui_canvas_stroke_circle(dyn_ui_t* ui, float cx, float cy, float r, uint32_t color, float line_w)
{
    float lw = line_w > 0 ? line_w : uw_hair(ui);
    if (!(r > 0) || !(color & 0xFFu))
        return;
    dyn_ui_canvas_stroke_rect(ui, cx - r, cy - r, r * 2, r * 2, color, lw, r);
}

void dyn_ui_canvas_arc(dyn_ui_t* ui, float cx, float cy, float r, float a0, float a1, uint32_t color, float line_w)
{
    float lw = line_w > 0 ? line_w : uw_hair(ui);
    float r_in, r_out, sweep;
    int segs;
    if (!(r > 0) || !(color & 0xFFu) || a0 == a1)
        return;
    sweep = a1 - a0;
    if (sweep > 6.283185307f)
        a1 = a0 + 6.283185307f;
    else if (sweep < -6.283185307f)
        a1 = a0 - 6.283185307f;
    r_in = r - lw * 0.5f;
    r_out = r + lw * 0.5f;
    segs = (int)fmaxf(6, fminf(64, ceilf(fabsf(a1 - a0) * r * 0.25f)));
    if (r_in < 0)
        r_in = 0;
    uw_draw_arc_tris(ui, cx, cy, r_in, r_out, a0, a1, segs, color);
}

void dyn_ui_canvas_line(dyn_ui_t* ui, float x0, float y0, float x1, float y1, uint32_t color, float line_w)
{
    uw_draw_seg(ui, x0, y0, x1, y1, line_w > 0 ? line_w : uw_hair(ui), color);
}

void dyn_ui_canvas_polyline(dyn_ui_t* ui, const dyn_ui_vertex* pts, int count, uint32_t color, float line_w)
{
    int i, nseg = count - 1;
    float h = (line_w > 0 ? line_w : uw_hair(ui)) * 0.5f;
    dyn_ui_vertex buf_s[64 * 6];
    dyn_ui_vertex* buf = buf_s;
    uint32_t vn = 0;
    if (count < 2 || !(h > 0) || !(color & 0xFFu))
        return;
    if (nseg > 64) {
        buf = malloc((size_t)nseg * 6 * sizeof(*buf));
        if (!buf)
            return;
    }
    for (i = 0; i < nseg; i++) {
        float x0 = pts[i].x, y0 = pts[i].y, x1 = pts[i + 1].x, y1 = pts[i + 1].y;
        float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy), nx, ny;
        dyn_ui_vertex* q;
        if (!(len > 1e-4f))
            continue;
        nx = -dy / len * h;
        ny = dx / len * h;
        q = buf + vn;
        q[0].x = x0 + nx, q[0].y = y0 + ny;
        q[1].x = x1 + nx, q[1].y = y1 + ny;
        q[2].x = x1 - nx, q[2].y = y1 - ny;
        q[3] = q[0];
        q[4] = q[2];
        q[5].x = x0 - nx, q[5].y = y0 - ny;
        vn += 6;
    }
    if (vn)
        dyn_ui_triangles(ui, buf, vn, color);
    if (buf != buf_s)
        free(buf);
}

void dyn_ui_canvas_polygon(dyn_ui_t* ui, const dyn_ui_vertex* pts, int count, uint32_t color)
{
    dyn_ui_vertex buf[256 * 3];
    int i, n;
    if (count < 3 || !(color & 0xFFu))
        return;
    n = count - 2;
    if (n > 256)
        n = 256;
    for (i = 0; i < n; i++) {
        buf[i * 3] = pts[0];
        buf[i * 3 + 1] = pts[i + 1];
        buf[i * 3 + 2] = pts[i + 2];
    }
    dyn_ui_triangles(ui, buf, (uint32_t)(n * 3), color);
}

void dyn_ui_canvas_text(dyn_ui_t* ui, float x, float y, const char* s, size_t n, uint32_t color, float px)
{
    const dyn_ui_theme* t = &ui->rt;
    float fpx = ui_finite(px > 0 ? px : t->font_px, 1.0f, 512.0f);
    dyn_ui_layout l = uw_l(UW_FIT, UW_FIT);
    l.floating = DYN_UI_FLOAT_PARENT;
    l.float_x = x;
    l.float_y = y;
    dyn_ui_open(ui, 0, &l, NULL);
    dyn_ui_text(ui, 0, s, n, uw_font(ui, fpx), fpx, color, 0, DYN_UI_START);
    dyn_ui_close(ui);
}

// Semantic button variants (default/primary/ghost/danger) with disabled, loading spinner and icon support.
int dyn_ui_w_button_ex(dyn_ui_t* ui, const char* s, size_t n, int variant, int disabled, int loading, uint32_t icon, dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    int blocked = disabled || loading;
    uint32_t bits = blocked ? 0 : dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
    uint32_t bg, bd, fg;
    float bw = t->border_w;
    dyn_ui_layout l = uw_l(width, UW_FIT);
    dyn_ui_style st;
    if (variant == DYN_UI_BTN_PRIMARY) {
        bg = blocked ? uw_blend_rgba(t->panel, t->accent, 110) : (bits & DYN_UI_ACTIVE) ? t->accent
            : (bits & DYN_UI_HOT)                                                       ? t->accent_hot
                                                                                        : t->accent;
        bd = !blocked && ui->focus == id && ui->focus_visible ? t->on_accent : 0;
        fg = blocked ? uw_with_alpha(t->on_accent, 170) : t->on_accent;
    } else if (variant == DYN_UI_BTN_DANGER) {
        uint32_t dhot = uw_blend_rgba(t->error, 0xFFFFFFFFu, 32);
        bg = blocked ? uw_blend_rgba(t->panel, t->error, 110) : (bits & DYN_UI_ACTIVE) ? t->error
            : (bits & DYN_UI_HOT)                                                      ? dhot
                                                                                       : t->error;
        bd = !blocked && ui->focus == id && ui->focus_visible ? t->on_accent : 0;
        fg = blocked ? uw_with_alpha(t->on_accent, 170) : t->on_accent;
    } else if (variant == DYN_UI_BTN_GHOST) {
        bg = blocked ? 0 : (bits & DYN_UI_ACTIVE) ? t->button_active
            : (bits & DYN_UI_HOT)                 ? t->button_hot
                                                  : 0;
        bd = !blocked && ui->focus == id && ui->focus_visible ? t->accent : 0;
        fg = blocked ? t->text_dim : t->text;
    } else {
        bg = blocked ? uw_blend_rgba(t->panel, t->button, 120) : uw_fill(bits, t->button, t->button_hot, t->button_active);
        bd = blocked ? uw_with_alpha(t->border, 120) : uw_border(ui, id);
        fg = blocked ? t->text_dim : t->text;
    }
    st = uw_s(bg, bd, bd ? bw : 0, t->radius);
    uw_pad(&l, (variant == DYN_UI_BTN_PRIMARY || variant == DYN_UI_BTN_DANGER) ? uw_px(ui, roundf(t->pad_x / ui->scale * 1.5f)) : t->pad_x, t->pad_y);
    l.h.min = t->min_target;
    l.align_x = DYN_UI_CENTER;
    l.align_y = DYN_UI_CENTER;
    l.dir = DYN_UI_ROW;
    l.gap = t->pad_x;
    l.interactive = !blocked;
    dyn_ui_open(ui, id, &l, &st);
    if (loading) {
        dyn_ui_w_spinner(ui, uw_lh(ui));
    } else if (icon) {
        int iw, ih;
        if (dyn_ui_image_size(ui, icon, &iw, &ih) == 0) {
            float iz = uw_lh(ui);
            dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
            dyn_ui_image(ui, 0, icon, &il, fg);
        }
    }
    if (uw_shown(s, n))
        uw_label_fit(ui, s, uw_shown(s, n), fg);
    dyn_ui_close(ui);
    return !blocked && uw_activated(ui, id, bits);
}

void dyn_ui_w_text_ex(dyn_ui_t* ui, const char* s, size_t n, uint32_t color, int wrap, int variant, uint8_t align)
{
    const dyn_ui_theme* t = &ui->rt;
    float px = t->font_px;
    int font = t->font;
    uint32_t col = color;
    if (variant == DYN_UI_TXT_TITLE)
        px = ui_finite(uw_px(ui, roundf(t->font_px / ui->scale * 1.35f)), 1.0f, 512.0f);
    else if (variant == DYN_UI_TXT_SUBTITLE)
        px = ui_finite(uw_px(ui, roundf(t->font_px / ui->scale * 1.15f)), 1.0f, 512.0f);
    else if (variant == DYN_UI_TXT_CAPTION) {
        px = ui_finite(uw_px(ui, roundf(t->font_px / ui->scale * 0.85f)), 1.0f, 512.0f);
        if (!col)
            col = t->text_dim;
    } else if (variant == DYN_UI_TXT_MONO) {
        font = 0;
    }
    if (!col)
        col = t->text;
    if (variant != DYN_UI_TXT_MONO)
        font = uw_font(ui, px);
    dyn_ui_text(ui, uw_tag(ui, 2, s, n), s, n, font, px, col, wrap ? DYN_UI_TEXT_WRAP : DYN_UI_TEXT_LINE, align);
}

static void uw_draw_status_badge(dyn_ui_t* ui, float iz, int kind, uint32_t sem)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
    dyn_ui_style is = uw_s(sem, 0, 0, t->radius > 0 ? iz * 0.5f : 0);
    float th = fmaxf(uw_hair(ui) * 2.0f, uw_px(ui, roundf(iz / ui->scale * 0.10f)));
    il.align_x = il.align_y = DYN_UI_CENTER;
    dyn_ui_open(ui, 0, &il, &is);
    if (kind == DYN_UI_ALERT_SUCCESS) {
        uw_draw_seg(ui, iz * 0.25f, iz * 0.50f, iz * 0.45f, iz * 0.70f, th, t->on_accent);
        uw_draw_seg(ui, iz * 0.40f, iz * 0.70f, iz * 0.75f, iz * 0.30f, th, t->on_accent);
    } else if (kind == DYN_UI_ALERT_ERROR) {
        uw_draw_seg(ui, iz * 0.30f, iz * 0.30f, iz * 0.70f, iz * 0.70f, th, t->on_accent);
        uw_draw_seg(ui, iz * 0.70f, iz * 0.30f, iz * 0.30f, iz * 0.70f, th, t->on_accent);
    } else if (kind == DYN_UI_ALERT_WARNING) {
        uw_draw_seg(ui, iz * 0.50f, iz * 0.25f, iz * 0.50f, iz * 0.55f, th, t->on_accent);
        uw_draw_circle_tris(ui, iz * 0.50f, iz * 0.75f, th * 0.5f, 8, t->on_accent);
    } else {
        uw_draw_circle_tris(ui, iz * 0.50f, iz * 0.30f, th * 0.5f, 8, t->on_accent);
        uw_draw_seg(ui, iz * 0.50f, iz * 0.45f, iz * 0.50f, iz * 0.75f, th, t->on_accent);
    }
    dyn_ui_close(ui);
}

void dyn_ui_w_open_dialog(dyn_ui_t* ui, const char* s, size_t n)
{
    dyn_ui_w_open_overlay(ui, s, n);
}

// Adaptive confirmation dialog: bottom Action Sheet on compact portrait phones, centered OS modal elsewhere.
// Cross-ref: ui-widgets-rich.c uib_dialog sets as_sheet and Windows vs macOS/iOS/Linux/Android button order.
int dyn_ui_w_dialog_begin(dyn_ui_t* ui, const char* s, size_t n, const char* title, size_t tn, const char* msg, size_t mn, int kind, float width,
    int as_sheet, int* depth)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id pid = uw_overlay_id(s, n);
    uint32_t sem = kind == DYN_UI_ALERT_SUCCESS ? t->success : kind == DYN_UI_ALERT_WARNING ? t->warning
        : kind == DYN_UI_ALERT_ERROR                                                        ? t->error
                                                                                            : t->info;
    int open;
    if (as_sheet) {
        float r = t->radius > 0 ? t->radius * 2 : uw_px(ui, 12);
        float wpad = uw_px(ui, roundf(t->window_pad / ui->scale * 1.5f));
        dyn_ui_layout pl = uw_l(UW_FIXED(ui->width), UW_FIT);
        dyn_ui_style ps = uw_s(t->popup, t->border, t->border_w, r);
        ps.shadow = uw_px(ui, 18);
        pl.h.max = uw_px(ui, roundf(ui->height / ui->scale * 0.85f));
        pl.dir = DYN_UI_COLUMN;
        pl.align_x = DYN_UI_START;
        pl.pad_l = wpad + ui->insets[0];
        pl.pad_r = wpad + ui->insets[2];
        pl.pad_t = t->window_pad;
        pl.pad_b = wpad + ui->insets[3];
        pl.gap = uw_px(ui, roundf(t->spacing / ui->scale * 1.5f));
        pl.clip_y = 1;
        open = uw_overlay_begin(ui, pid, depth, &pl, &ps, DYN_UI_COLUMN, DYN_UI_START, DYN_UI_END);
        if (open) {
            dyn_ui_layout hl = uw_l(UW_GROW(1), UW_FIT);
            hl.align_x = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &hl, NULL);
            {
                dyn_ui_layout gl = uw_l(UW_FIXED(uw_px(ui, 36)), UW_FIXED(uw_px(ui, 4)));
                dyn_ui_style gs = uw_s(t->border, 0, 0, uw_px(ui, 2));
                dyn_ui_open(ui, 0, &gl, &gs);
                dyn_ui_close(ui);
            }
            dyn_ui_close(ui);
        }
    } else {
        float safe_w = ui->width - ui->insets[0] - ui->insets[2] - 2 * t->window_pad;
        float wpad = uw_px(ui, roundf(t->window_pad / ui->scale * 1.5f));
        float mw = width > 0 ? width : uw_px(ui, 420);
        dyn_ui_layout pl;
        dyn_ui_style ps = uw_s(t->popup, t->border, t->border_w, t->radius);
        if (safe_w > 0 && mw > safe_w)
            mw = safe_w;
        ps.shadow = uw_px(ui, 20);
        pl = uw_l(UW_FIXED(mw), UW_FIT);
        pl.h.max = uw_px(ui, roundf((ui->height - ui->insets[1] - ui->insets[3]) / ui->scale * 0.88f));
        pl.dir = DYN_UI_COLUMN;
        pl.gap = uw_px(ui, roundf(t->spacing / ui->scale * 1.5f));
        pl.clip_y = 1;
        uw_pad(&pl, wpad, wpad);
        open = uw_overlay_begin(ui, pid, depth, &pl, &ps, DYN_UI_COLUMN, DYN_UI_CENTER, DYN_UI_CENTER);
    }
    if (open) {
        if (tn || mn) {
            dyn_ui_layout hdr = uw_l(UW_GROW(1), UW_FIT);
            hdr.dir = DYN_UI_ROW;
            hdr.gap = uw_px(ui, roundf(t->pad_x / ui->scale * 1.5f));
            hdr.align_y = DYN_UI_START;
            dyn_ui_open(ui, 0, &hdr, NULL);
            uw_draw_status_badge(ui, uw_lhx(ui, 1.5f), kind, sem);
            {
                dyn_ui_layout tc = uw_l(UW_GROW(1), UW_FIT);
                tc.dir = DYN_UI_COLUMN;
                tc.gap = uw_px(ui, 3);
                dyn_ui_open(ui, 0, &tc, NULL);
                if (tn)
                    dyn_ui_w_text_ex(ui, title, tn, t->text, 1, DYN_UI_TXT_SUBTITLE, DYN_UI_START);
                if (mn)
                    dyn_ui_text(ui, 0, msg, mn, t->font, t->font_px, t->text_dim, DYN_UI_TEXT_WRAP, DYN_UI_START);
                dyn_ui_close(ui);
            }
            dyn_ui_close(ui);
        }
    }
    return open;
}

int dyn_ui_w_dialog_end(dyn_ui_t* ui, const char* confirm_s, size_t confirm_n, const char* cancel_s, size_t cancel_n, int destructive, int as_sheet,
    int win_order, int depth)
{
    const dyn_ui_theme* t = &ui->rt;
    int res = 0;
    int cvar = destructive ? DYN_UI_BTN_DANGER : DYN_UI_BTN_PRIMARY;
    if (as_sheet) {
        dyn_ui_layout col = uw_l(UW_GROW(1), UW_FIT);
        col.dir = DYN_UI_COLUMN;
        col.gap = t->spacing;
        dyn_ui_open(ui, 0, &col, NULL);
        if (confirm_n && dyn_ui_w_button_ex(ui, confirm_s, confirm_n, cvar, 0, 0, 0, UW_GROW(1)))
            res = 1;
        if (cancel_n && dyn_ui_w_button_ex(ui, cancel_s, cancel_n, DYN_UI_BTN_DEFAULT, 0, 0, 0, UW_GROW(1)))
            res = 2;
        dyn_ui_close(ui);
    } else {
        dyn_ui_layout row = uw_l(UW_GROW(1), UW_FIT);
        row.dir = DYN_UI_ROW;
        row.gap = t->pad_x;
        row.align_x = DYN_UI_END;
        row.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &row, NULL);
        if (win_order) {
            if (confirm_n && dyn_ui_w_button_ex(ui, confirm_s, confirm_n, cvar, 0, 0, 0, UW_FIT))
                res = 1;
            if (cancel_n && dyn_ui_w_button_ex(ui, cancel_s, cancel_n, DYN_UI_BTN_DEFAULT, 0, 0, 0, UW_FIT))
                res = 2;
        } else {
            if (cancel_n && dyn_ui_w_button_ex(ui, cancel_s, cancel_n, DYN_UI_BTN_DEFAULT, 0, 0, 0, UW_FIT))
                res = 2;
            if (confirm_n && dyn_ui_w_button_ex(ui, confirm_s, confirm_n, cvar, 0, 0, 0, UW_FIT))
                res = 1;
        }
        dyn_ui_close(ui);
    }
    if (res)
        dyn_ui_w_close_popup(ui);
    dyn_ui_w_overlay_end(ui, depth);
    return res;
}

int dyn_ui_w_empty_state(dyn_ui_t* ui, const char* title, size_t tn, const char* msg, size_t mn, const char* action, size_t an, int icon_kind,
    dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, title, tn);
    dyn_ui_layout box = uw_l(width, UW_FIT);
    dyn_ui_style bs = uw_s(t->panel, t->border, t->border_w, t->radius);
    float iz = uw_px(ui, 44), th = uw_px(ui, 2);
    uint32_t ic_col = icon_kind == DYN_UI_ICON_ERROR ? t->error : icon_kind == DYN_UI_ICON_OFFLINE ? t->warning
                                                                                                    : t->accent;
    int clicked = 0;
    box.dir = DYN_UI_COLUMN;
    box.align_x = DYN_UI_CENTER;
    box.gap = uw_px(ui, roundf(t->spacing / ui->scale * 1.5f));
    uw_pad(&box, uw_px(ui, roundf(t->window_pad / ui->scale * 2.5f)), uw_px(ui, roundf(t->window_pad / ui->scale * 2.5f)));
    dyn_ui_open(ui, id, &box, &bs);
    {
        dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
        dyn_ui_style is = uw_s(uw_blend_rgba(t->panel, ic_col, 36), 0, 0, iz * 0.5f);
        dyn_ui_open(ui, 0, &il, &is);
        if (icon_kind == DYN_UI_ICON_SEARCH) {
            uw_draw_arc_tris(ui, iz * 0.44f, iz * 0.44f, iz * 0.14f, iz * 0.21f, 0, 6.283185307f, 20, ic_col);
            uw_draw_seg(ui, iz * 0.58f, iz * 0.58f, iz * 0.76f, iz * 0.76f, th * 1.25f, ic_col);
        } else if (icon_kind == DYN_UI_ICON_ERROR) {
            uw_draw_seg(ui, iz * 0.32f, iz * 0.32f, iz * 0.68f, iz * 0.68f, th * 1.25f, ic_col);
            uw_draw_seg(ui, iz * 0.68f, iz * 0.32f, iz * 0.32f, iz * 0.68f, th * 1.25f, ic_col);
        } else if (icon_kind == DYN_UI_ICON_OFFLINE) {
            uw_draw_arc_tris(ui, iz * 0.50f, iz * 0.66f, iz * 0.22f, iz * 0.29f, 3.8f, 5.62f, 16, ic_col);
            uw_draw_circle_tris(ui, iz * 0.50f, iz * 0.68f, iz * 0.06f, 10, ic_col);
            uw_draw_seg(ui, iz * 0.28f, iz * 0.28f, iz * 0.72f, iz * 0.72f, th, ic_col);
        } else if (icon_kind == DYN_UI_ICON_FOLDER) {
            uw_float_rect(ui, iz * 0.24f, iz * 0.32f, iz * 0.24f, iz * 0.10f, ic_col, uw_px(ui, 1));
            uw_float_rect(ui, iz * 0.24f, iz * 0.38f, iz * 0.52f, iz * 0.34f, ic_col, uw_px(ui, 2));
        } else {
            uw_draw_seg(ui, iz * 0.26f, iz * 0.54f, iz * 0.36f, iz * 0.32f, th, ic_col);
            uw_draw_seg(ui, iz * 0.36f, iz * 0.32f, iz * 0.64f, iz * 0.32f, th, ic_col);
            uw_draw_seg(ui, iz * 0.64f, iz * 0.32f, iz * 0.74f, iz * 0.54f, th, ic_col);
            uw_float_rect(ui, iz * 0.26f, iz * 0.54f, iz * 0.48f, iz * 0.18f, ic_col, uw_px(ui, 2));
        }
        dyn_ui_close(ui);
    }
    if (uw_shown(title, tn))
        dyn_ui_w_text_ex(ui, title, uw_shown(title, tn), t->text, 1, DYN_UI_TXT_SUBTITLE, DYN_UI_CENTER);
    if (mn)
        dyn_ui_text(ui, 0, msg, mn, t->font, t->font_px, t->text_dim, DYN_UI_TEXT_WRAP, DYN_UI_CENTER);
    if (an) {
        dyn_ui_push_id(ui, id);
        clicked = dyn_ui_w_button_ex(ui, action, an, DYN_UI_BTN_PRIMARY, 0, 0, 0, UW_FIT);
        dyn_ui_pop_id(ui);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
    return clicked;
}

void dyn_ui_w_timeline(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_timeline_item* items, int count, int compact)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    dyn_ui_layout col = uw_l(UW_GROW(1), UW_FIT);
    float dot_z = uw_px(ui, 10), rail_w = uw_px(ui, 18);
    int k;
    col.dir = DYN_UI_COLUMN;
    col.gap = 0;
    dyn_ui_open(ui, id, &col, NULL);
    for (k = 0; k < count; k++) {
        const dyn_ui_timeline_item* it = &items[k];
        uint32_t dc = it->kind == DYN_UI_ALERT_SUCCESS ? t->success : it->kind == DYN_UI_ALERT_WARNING ? t->warning
            : it->kind == DYN_UI_ALERT_ERROR                                                           ? t->error
                                                                                                       : t->info;
        dyn_ui_layout row = uw_l(UW_GROW(1), UW_FIT);
        dyn_ui_layout rail = uw_l(UW_FIXED(rail_w), UW_GROW(1));
        dyn_ui_layout body = uw_l(UW_GROW(1), UW_FIT);
        row.dir = DYN_UI_ROW;
        row.gap = t->pad_x;
        row.align_y = DYN_UI_START;
        dyn_ui_open(ui, 0, &row, NULL);
        rail.dir = DYN_UI_COLUMN;
        rail.align_x = DYN_UI_CENTER;
        rail.pad_t = uw_px(ui, 3);
        dyn_ui_open(ui, 0, &rail, NULL);
        {
            dyn_ui_layout dl = uw_l(UW_FIXED(dot_z), UW_FIXED(dot_z));
            dyn_ui_style ds = uw_s(dc, uw_blend_rgba(t->panel, dc, 64), uw_px(ui, 2), t->radius > 0 ? dot_z * 0.5f : 0);
            dyn_ui_open(ui, 0, &dl, &ds);
            dyn_ui_close(ui);
        }
        if (k + 1 < count) {
            dyn_ui_layout ln = uw_l(UW_FIXED(uw_hair(ui) * 2), UW_GROW(1));
            ln.h.min = compact ? uw_px(ui, 12) : uw_px(ui, 20);
            uw_rect(ui, ln, t->border);
        }
        dyn_ui_close(ui);
        body.dir = DYN_UI_COLUMN;
        body.gap = uw_px(ui, 2);
        body.pad_b = k + 1 < count ? (compact ? t->spacing : t->spacing * 2) : 0;
        dyn_ui_open(ui, 0, &body, NULL);
        {
            dyn_ui_layout hr = uw_l(UW_GROW(1), UW_FIT);
            hr.dir = DYN_UI_ROW;
            hr.gap = t->pad_x;
            hr.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &hr, NULL);
            if (it->title_n)
                uw_label_fit(ui, it->title, it->title_n, t->text);
            uw_rect(ui, uw_l(UW_GROW(1), UW_FIXED(1)), 0);
            if (it->time_n)
                uw_text(ui, it->time, it->time_n, t->text_dim);
            dyn_ui_close(ui);
        }
        if (it->sub_n)
            dyn_ui_text(ui, 0, it->sub, it->sub_n, t->font, t->font_px, t->text_dim, DYN_UI_TEXT_WRAP, DYN_UI_START);
        dyn_ui_close(ui);
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
}

void dyn_ui_w_key_value(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_kv_item* items, int count, int cols)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    dyn_ui_layout gl = uw_l(UW_GROW(1), UW_FIT);
    int k, nc = cols < 1 ? 1 : cols > 8 ? 8
                                        : cols;
    gl.dir = DYN_UI_ROW;
    gl.gap = uw_px(ui, roundf(t->spacing / ui->scale * 1.5f));
    dyn_ui_open_grid(ui, id, &gl, NULL, nc, gl.gap);
    for (k = 0; k < count; k++) {
        const dyn_ui_kv_item* it = &items[k];
        dyn_ui_layout cell = uw_l(UW_GROW(1), UW_FIT);
        dyn_ui_style cs = uw_s(t->frame, t->border, t->border_w, t->radius);
        cell.dir = DYN_UI_COLUMN;
        cell.gap = uw_px(ui, 2);
        uw_pad(&cell, uw_px(ui, roundf(t->pad_x / ui->scale * 1.25f)), uw_px(ui, roundf(t->pad_y / ui->scale * 1.25f)));
        dyn_ui_open(ui, 0, &cell, &cs);
        if (it->key_n)
            dyn_ui_w_text_ex(ui, it->key, it->key_n, t->text_dim, 0, DYN_UI_TXT_CAPTION, DYN_UI_START);
        {
            dyn_ui_layout vr = uw_l(UW_GROW(1), UW_FIT);
            vr.dir = DYN_UI_ROW;
            vr.gap = t->pad_x;
            vr.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &vr, NULL);
            if (it->val_n)
                uw_label_fit(ui, it->val, it->val_n, t->text);
            if (it->badge_n)
                dyn_ui_w_badge(ui, it->badge, it->badge_n, it->badge_color);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
}

void dyn_ui_w_progress_ring(dyn_ui_t* ui, double fraction, float size, float thickness, uint32_t color, const char* label, size_t ln)
{
    const dyn_ui_theme* t = &ui->rt;
    float sz = size > 0 ? size : uw_px(ui, 44);
    float th = thickness > 0 ? thickness : uw_px(ui, roundf(sz / ui->scale * 0.12f));
    float r_out = sz * 0.5f - uw_px(ui, 1), r_in = r_out - th;
    uint32_t col = color ? color : t->accent;
    dyn_ui_layout l = uw_l(UW_FIXED(sz), UW_FIXED(sz));
    int indet = fraction < 0 || !isfinite(fraction);
    if (r_in < uw_px(ui, 2))
        r_in = uw_px(ui, 2);
    l.align_x = l.align_y = DYN_UI_CENTER;
    dyn_ui_open(ui, uw_tag(ui, 9, label ? label : "", ln), &l, NULL);
    uw_draw_arc_tris(ui, sz * 0.5f, sz * 0.5f, r_in, r_out, 0, 6.283185307f, 32, t->button);
    if (indet) {
        float a0 = t->reduced_motion > 0 ? -1.5707963f : (float)fmod(ui->now * 4.2, 6.283185307) - 1.5707963f;
        uw_draw_arc_tris(ui, sz * 0.5f, sz * 0.5f, r_in, r_out, a0, a0 + 1.8849556f, 14, col);
        if (!(t->reduced_motion > 0))
            dyn_ui_wake_at(ui, ui->now + 1.0 / 60.0);
    } else {
        float f = fraction > 1.0 ? 1.0f : (float)fraction;
        if (f > 0.002f)
            uw_draw_arc_tris(ui, sz * 0.5f, sz * 0.5f, r_in, r_out, -1.5707963f, -1.5707963f + 6.283185307f * f, (int)fmaxf(4, ceilf(32.0f * f)), col);
    }
    if (ln) {
        float lpx = ui_finite(uw_px(ui, roundf(fminf(t->font_px, sz * 0.28f) / ui->scale)), 1.0f, 512.0f);
        dyn_ui_text(ui, 0, label, ln, uw_font(ui, lpx), lpx, t->text, 0, DYN_UI_CENTER);
    }
    dyn_ui_close(ui);
}

static int uw_eq_ci(const char* a, size_t an, const char* b)
{
    size_t i = 0;
    while (i < an && b[i]) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z')
            ca += 32;
        if (cb >= 'A' && cb <= 'Z')
            cb += 32;
        if (ca != cb)
            return 0;
        i++;
    }
    return i == an && b[i] == 0;
}

// Platform-aware keyboard shortcut keycaps: maps "Mod" to Cmd on Apple OSes and Ctrl on Windows/Linux/Android.
// Cross-ref: ui-widgets-rich.c uib_kbd derives is_apple from u->platform.
void dyn_ui_w_kbd(dyn_ui_t* ui, const char* s, size_t n, int is_apple)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_tag(ui, 10, s, n);
    dyn_ui_layout row = uw_l(UW_FIT, UW_FIT);
    size_t i = 0;
    int part = 0;
    row.dir = DYN_UI_ROW;
    row.gap = uw_px(ui, 3);
    row.align_y = DYN_UI_CENTER;
    dyn_ui_open(ui, id, &row, NULL);
    while (i < n && part < 8) {
        size_t start = i, end;
        if (s[i] == '+') {
            end = ++i;
            if (i < n && s[i] == '+')
                i++;
        } else {
            while (i < n && s[i] != '+')
                i++;
            end = i;
            if (i < n && s[i] == '+')
                i++;
            while (start < end && s[start] == ' ')
                start++;
            while (end > start && s[end - 1] == ' ')
                end--;
        }
        if (end > start) {
            const char* tok = s + start;
            size_t tn = end - start;
            dyn_ui_layout kl = uw_l(UW_FIT, UW_FIT);
            dyn_ui_style ks = uw_s(t->frame, t->border, t->border_w, t->radius > 0 ? fminf(t->radius, uw_px(ui, 4)) : 0);
            if (uw_eq_ci(tok, tn, "mod")) {
                tok = is_apple ? "Cmd" : "Ctrl";
                tn = strlen(tok);
            } else if (uw_eq_ci(tok, tn, "alt") && is_apple) {
                tok = "Opt";
                tn = 3;
            } else if (uw_eq_ci(tok, tn, "escape")) {
                tok = "Esc";
                tn = 3;
            }
            uw_pad(&kl, uw_px(ui, 5), uw_px(ui, 2));
            kl.w.min = uw_lh(ui);
            kl.align_x = kl.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &kl, &ks);
            dyn_ui_w_text_ex(ui, tok, tn, t->text, 0, DYN_UI_TXT_CAPTION, DYN_UI_CENTER);
            dyn_ui_close(ui);
            part++;
        }
    }
    dyn_ui_close(ui);
    ui->last_id = id;
}

// Structured settings/navigation row with leading avatar/icon, title/subtitle, trailing value, badge and chevron.
int dyn_ui_w_list_item(dyn_ui_t* ui, const char* title, size_t tn, const char* sub, size_t sn, uint32_t icon, const char* av, size_t avn,
    const char* trail, size_t trn, const char* badge, size_t bn, uint32_t bcol, int chevron, int selected, int disabled, dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, title, tn);
    uint32_t bits = disabled ? 0 : dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
    uint32_t bg = selected ? t->selection : (!disabled && (bits & DYN_UI_ACTIVE)) ? t->frame_active
        : (!disabled && (bits & DYN_UI_HOT))                                      ? t->frame_hot
                                                                                  : 0;
    uint32_t bd = (!disabled && ui->focus == id && ui->focus_visible) ? t->accent : 0;
    dyn_ui_layout row = uw_l(width, UW_FIT);
    dyn_ui_style rs = uw_s(bg, bd, bd ? t->border_w : 0, t->radius);
    row.dir = DYN_UI_ROW;
    row.align_y = DYN_UI_CENTER;
    row.gap = uw_px(ui, 10);
    row.h.min = fmaxf(t->min_target, uw_lh(ui) + 2 * t->pad_y);
    row.clip_x = DYN_UI_CLIP_ONLY;
    row.interactive = !disabled;
    uw_pad(&row, uw_px(ui, 10), t->pad_y);
    dyn_ui_open(ui, id, &row, &rs);
    if (avn) {
        dyn_ui_w_avatar(ui, av, avn, icon, uw_px(ui, 30));
    } else if (icon) {
        int iw, ih;
        if (dyn_ui_image_size(ui, icon, &iw, &ih) == 0) {
            float iz = uw_px(ui, 18);
            dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
            dyn_ui_image(ui, 0, icon, &il, disabled ? t->text_dim : 0xFFFFFFFFu);
        }
    }
    {
        dyn_ui_layout mid = uw_l(UW_GROW(1), UW_FIT);
        mid.dir = DYN_UI_COLUMN;
        mid.gap = uw_px(ui, 1);
        mid.w.min = 0;
        dyn_ui_open(ui, 0, &mid, NULL);
        if (uw_shown(title, tn))
            uw_label_fit(ui, title, uw_shown(title, tn), disabled ? t->text_dim : t->text);
        if (sn)
            dyn_ui_w_text_ex(ui, sub, sn, t->text_dim, 0, DYN_UI_TXT_CAPTION, DYN_UI_START);
        dyn_ui_close(ui);
    }
    if (trn)
        uw_text(ui, trail, trn, t->text_dim);
    if (bn)
        dyn_ui_w_badge(ui, badge, bn, bcol);
    if (chevron) {
        float cz = uw_px(ui, 10), th = uw_hair(ui) * 1.5f;
        dyn_ui_layout cl = uw_l(UW_FIXED(cz), UW_FIXED(cz));
        dyn_ui_open(ui, 0, &cl, NULL);
        uw_draw_seg(ui, cz * 0.30f, cz * 0.20f, cz * 0.70f, cz * 0.50f, th, t->text_dim);
        uw_draw_seg(ui, cz * 0.70f, cz * 0.50f, cz * 0.30f, cz * 0.80f, th, t->text_dim);
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
    return !disabled && uw_activated(ui, id, bits);
}

// Live presence/health indicator dot with optional pulse animation (honors theme.reduced_motion).
void dyn_ui_w_status_dot(dyn_ui_t* ui, const char* s, size_t n, int kind, uint32_t color, int pulse, float size)
{
    const dyn_ui_theme* t = &ui->rt;
    float dz = size > 0 ? size : uw_px(ui, 8);
    uint32_t col = color ? color : kind == DYN_UI_STATUS_ONLINE ? t->success
        : (kind == DYN_UI_STATUS_BUSY || kind == DYN_UI_STATUS_ERROR) ? t->error
        : (kind == DYN_UI_STATUS_AWAY || kind == DYN_UI_STATUS_WARNING) ? t->warning
        : kind == DYN_UI_STATUS_INFO ? t->info
                                     : t->text_dim;
    dyn_ui_layout row = uw_l(UW_FIT, UW_FIT);
    row.dir = DYN_UI_ROW;
    row.align_y = DYN_UI_CENTER;
    row.gap = uw_px(ui, 6);
    dyn_ui_open(ui, uw_tag(ui, 11, s, n), &row, NULL);
    {
        float pad = pulse ? uw_px(ui, 4) : 0;
        float box = dz + pad * 2;
        dyn_ui_layout dl = uw_l(UW_FIXED(box), UW_FIXED(box));
        dl.align_x = dl.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &dl, NULL);
        if (pulse) {
            int anim = !(t->reduced_motion > 0);
            float ph = anim ? (float)fmod(ui->now * 1.2, 1.0) : 0.45f;
            float pr = dz * 0.5f + pad * ph;
            unsigned pa = (unsigned)((1.0f - ph) * 140.0f);
            if (pa > 4)
                uw_draw_circle_tris(ui, box * 0.5f, box * 0.5f, pr, 16, uw_with_alpha(col, pa));
            if (anim)
                dyn_ui_wake_at(ui, ui->now + 1.0 / 30.0);
        }
        {
            dyn_ui_layout core = uw_l(UW_FIXED(dz), UW_FIXED(dz));
            dyn_ui_style cs = uw_s(col, 0, 0, t->radius > 0 ? dz * 0.5f : 0);
            dyn_ui_open(ui, 0, &core, &cs);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    if (uw_shown(s, n))
        uw_text(ui, s, uw_shown(s, n), t->text);
    dyn_ui_close(ui);
}

// Overlapping circular avatar stack with crisp separator ring and "+N" overflow pill.
void dyn_ui_w_avatar_group(dyn_ui_t* ui, const dyn_ui_avatar_item* items, int count, int max_vis, float size)
{
    const dyn_ui_theme* t = &ui->rt;
    static const uint32_t palette[6] = { 0x3D7EFFFFu, 0x2E9E6BFFu, 0xC2563AFFu, 0x8A5CD6FFu, 0xD49A1EFFu, 0x2A9DB0FFu };
    float z = size > 0 ? size : uw_px(ui, 28);
    float ring = uw_px(ui, 2);
    float step = uw_px(ui, roundf(z / ui->scale * 0.72f));
    int mv = max_vis > 0 ? max_vis : 5;
    int shown = count > mv ? mv : count;
    int extra = count - shown;
    int slots = shown + (extra > 0 ? 1 : 0);
    float tw = slots > 0 ? z + (float)(slots - 1) * step : 0;
    dyn_ui_layout l = uw_l(UW_FIXED(tw), UW_FIXED(z));
    int k;
    dyn_ui_open(ui, uw_tag(ui, 12, items && count > 0 ? items[0].name : "", items && count > 0 ? items[0].name_n : 0), &l, NULL);
    for (k = 0; k < shown; k++) {
        const dyn_ui_avatar_item* it = &items[k];
        dyn_ui_id h = dyn_ui_hash(0, it->name, it->name_n);
        dyn_ui_layout al = uw_l(UW_FIXED(z), UW_FIXED(z));
        dyn_ui_style as = uw_s(palette[h % 6], t->panel, ring, t->radius > 0 ? z * 0.5f : 0);
        int iw, ih;
        al.floating = DYN_UI_FLOAT_PARENT;
        al.float_x = (float)k * step;
        al.float_y = 0;
        al.align_x = al.align_y = DYN_UI_CENTER;
        if (it->image && dyn_ui_image_size(ui, it->image, &iw, &ih) == 0) {
            dyn_ui_open(ui, 0, &al, &as);
            {
                float iz = fmaxf(uw_px(ui, 4), z - 2 * ring);
                dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
                dyn_ui_image_ex(ui, 0, it->image, &il, 0xFFFFFFFFu, t->radius > 0 ? iz * 0.5f : 0);
            }
            dyn_ui_close(ui);
        } else {
            char ini[8];
            size_t j = 0, p = 0;
            int start = 1;
            while (p < it->name_n && j < 2) {
                size_t at = p;
                uint32_t cp = ui_utf8(it->name, it->name_n, &p);
                if (cp == ' ') {
                    start = 1;
                    continue;
                }
                if (start) {
                    if (cp >= 'a' && cp <= 'z')
                        cp -= 32;
                    if (cp < 0x80)
                        ini[j++] = (char)cp;
                    else if (p - at <= 4 && j == 0) {
                        memcpy(ini, it->name + at, p - at);
                        j = p - at;
                        break;
                    }
                    start = 0;
                }
            }
            dyn_ui_open(ui, 0, &al, &as);
            if (j) {
                float fpx = ui_finite(uw_px(ui, roundf(z / ui->scale * 0.38f)), 1.0f, 512.0f);
                dyn_ui_text(ui, 0, ini, j, uw_font(ui, fpx), fpx, t->on_accent, 0, DYN_UI_CENTER);
            }
            dyn_ui_close(ui);
        }
    }
    if (extra > 0) {
        char buf[16];
        int bn = snprintf(buf, sizeof(buf), "+%d", extra);
        dyn_ui_layout el = uw_l(UW_FIXED(z), UW_FIXED(z));
        dyn_ui_style es = uw_s(t->button, t->panel, ring, t->radius > 0 ? z * 0.5f : 0);
        float fpx = ui_finite(uw_px(ui, roundf(z / ui->scale * 0.36f)), 1.0f, 512.0f);
        el.floating = DYN_UI_FLOAT_PARENT;
        el.float_x = (float)shown * step;
        el.float_y = 0;
        el.align_x = el.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &el, &es);
        dyn_ui_text(ui, 0, buf, (size_t)bn, uw_font(ui, fpx), fpx, t->text, 0, DYN_UI_CENTER);
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
}

// Connected strip of action buttons sharing one outer border with hairline internal dividers.
int dyn_ui_w_button_group(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_btn_item* items, int count, int vertical, dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id gid = uw_id(ui, s, n);
    dyn_ui_layout g = uw_l(width, UW_FIT);
    dyn_ui_style gs = uw_s(t->button, t->border, t->border_w, t->radius);
    int k, clicked = -1;
    g.dir = vertical ? DYN_UI_COLUMN : DYN_UI_ROW;
    g.gap = 0;
    g.clip_x = g.clip_y = DYN_UI_CLIP_ONLY;
    uw_pad(&g, t->border_w, t->border_w);
    dyn_ui_open(ui, gid, &g, &gs);
    for (k = 0; k < count; k++) {
        const dyn_ui_btn_item* it = &items[k];
        dyn_ui_id id = uw_sub(gid, (uint32_t)k);
        uint32_t bits = it->disabled ? 0 : dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
        uint32_t bg = it->active ? ((bits & DYN_UI_HOT) ? t->accent_hot : t->accent)
            : it->disabled        ? uw_blend_rgba(t->panel, t->button, 120)
                                  : uw_fill(bits, t->button, t->button_hot, t->button_active);
        uint32_t fg = it->active ? t->on_accent : it->disabled ? t->text_dim
                                                               : t->text;
        uint32_t bd = (!it->disabled && ui->focus == id && ui->focus_visible) ? t->accent : 0;
        dyn_ui_layout bl = uw_l(vertical ? UW_GROW(1) : (width.kind == DYN_UI_FIT ? UW_FIT : UW_GROW(1)), UW_FIT);
        dyn_ui_style bs = uw_s(bg, bd, bd ? t->border_w : 0, 0);
        if (k > 0) {
            dyn_ui_layout dl = vertical ? uw_l(UW_GROW(1), UW_FIXED(uw_hair(ui))) : uw_l(UW_FIXED(uw_hair(ui)), UW_GROW(1));
            uw_rect(ui, dl, t->border);
        }
        bl.dir = DYN_UI_ROW;
        bl.align_x = DYN_UI_CENTER;
        bl.align_y = DYN_UI_CENTER;
        bl.gap = t->pad_x;
        bl.h.min = t->min_target;
        bl.interactive = !it->disabled;
        uw_pad(&bl, uw_px(ui, 10), t->pad_y);
        dyn_ui_open(ui, id, &bl, &bs);
        if (it->icon) {
            int iw, ih;
            if (dyn_ui_image_size(ui, it->icon, &iw, &ih) == 0) {
                float iz = uw_lh(ui);
                dyn_ui_layout il = uw_l(UW_FIXED(iz), UW_FIXED(iz));
                dyn_ui_image(ui, 0, it->icon, &il, fg);
            }
        }
        if (it->label_n)
            uw_label_fit(ui, it->label, it->label_n, fg);
        dyn_ui_close(ui);
        if (!it->disabled && uw_activated(ui, id, bits))
            clicked = k;
    }
    dyn_ui_close(ui);
    uw_items(ui, gid, gid, 0);
    return clicked;
}

// Segmented OTP / 2FA verification code entry with auto-advance, paste and Backspace retreat.
const char* dyn_ui_w_pin_input(dyn_ui_t* ui, const char* s, size_t n, const char* val, size_t vn, int length, int mask, int numeric, size_t* out_n,
    int* changed)
{
    const dyn_ui_theme* t = &ui->rt;
    struct uw_state* w = uw_get(ui);
    dyn_ui_id id = uw_id(ui, s, n);
    uint32_t bits = dyn_ui_interact(ui, id, DYN_UI_FOCUSABLE);
    int len = length < 2 ? 2 : length > 12 ? 12
                                           : length;
    int cur_n = 0, k, focused;
    char buf[16];
    float cell = fmaxf(t->min_target, uw_px(ui, 38));
    dyn_ui_layout row = uw_l(UW_FIT, UW_FIT);
    *changed = 0;
    for (k = 0; k < (int)vn && cur_n < len; k++) {
        unsigned char c = (unsigned char)val[k];
        if (c < 0x20 || c > 0x7E)
            continue;
        if (numeric && (c < '0' || c > '9'))
            continue;
        buf[cur_n++] = (char)c;
    }
    if (bits & DYN_UI_PRESSED)
        ui->focus = id;
    focused = ui->focus == id;
    if (focused) {
        const ui_event* ev = ui->ev_frame.p;
        size_t ei, nev = ui->ev_frame.n;
        dyn_ui_rect box;
        float gap = uw_px(ui, 6);
        int active_idx;
        for (ei = 0; ei < nev; ei++) {
            if (ev[ei].kind == 2) {
                uint32_t c = ev[ei].cp;
                if (cur_n < len && c >= 0x20 && c <= 0x7E && (!numeric || (c >= '0' && c <= '9'))) {
                    buf[cur_n++] = (char)c;
                    *changed = 1;
                }
            } else if (ev[ei].kind == 1) {
                int cmd = ev[ei].mods & (DYN_UI_MOD_CTRL | DYN_UI_MOD_SUPER);
                if (ev[ei].key == DYN_UI_KEY_BACKSPACE && cur_n > 0) {
                    cur_n--;
                    *changed = 1;
                } else if (ev[ei].key == DYN_UI_KEY_ESCAPE) {
                    ui->focus = 0;
                    focused = 0;
                    break;
                } else if (cmd && ev[ei].key == DYN_UI_KEY_V) {
                    size_t cn = 0, ci;
                    const char* cs = ui->clip_get ? ui->clip_get(ui->clip_ud, &cn) : ui->clip;
                    if (!ui->clip_get)
                        cn = ui->clip_n;
                    for (ci = 0; cs && ci < cn && cur_n < len; ci++) {
                        unsigned char c = (unsigned char)cs[ci];
                        if (c >= 0x20 && c <= 0x7E && (!numeric || (c >= '0' && c <= '9'))) {
                            buf[cur_n++] = (char)c;
                            *changed = 1;
                        }
                    }
                }
            }
        }
        if (focused) {
            ui->editing = 1;
            active_idx = cur_n < len ? cur_n : len - 1;
            if (dyn_ui_box(ui, id, &box)) {
                ui->edit_rect.x = box.x + (float)active_idx * (cell + gap) + cell * 0.5f;
                ui->edit_rect.y = box.y + (cell - uw_lh(ui)) * 0.5f;
                ui->edit_rect.w = uw_hair(ui);
                ui->edit_rect.h = uw_lh(ui);
            }
        }
    }
    {
        size_t shown_n = uw_shown(s, n);
        if (shown_n) {
            dyn_ui_layout col = uw_l(UW_FIT, UW_FIT);
            col.dir = DYN_UI_COLUMN;
            col.gap = uw_px(ui, 4);
            dyn_ui_open(ui, 0, &col, NULL);
            uw_text(ui, s, shown_n, t->text_dim);
        }
        row.dir = DYN_UI_ROW;
        row.gap = uw_px(ui, 6);
        row.align_y = DYN_UI_CENTER;
        row.interactive = 1;
        dyn_ui_open(ui, id, &row, NULL);
        for (k = 0; k < len; k++) {
            int active_cell = focused && (k == cur_n || (cur_n == len && k == len - 1));
            uint32_t bd = active_cell ? t->accent : (ui->w && ui->w->field_error) ? t->error
                                                                                 : t->border;
            dyn_ui_layout cl = uw_l(UW_FIXED(cell), UW_FIXED(cell));
            dyn_ui_style cs = uw_s(active_cell ? t->frame_hot : t->frame, bd, active_cell ? fmaxf(t->border_w, uw_px(ui, 2)) : t->border_w, t->radius);
            cl.align_x = cl.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &cl, &cs);
            if (k < cur_n) {
                if (mask) {
                    uw_draw_circle_tris(ui, cell * 0.5f, cell * 0.5f, uw_px(ui, 4), 12, t->text);
                } else {
                    float fpx = ui_finite(uw_px(ui, roundf(t->font_px / ui->scale * 1.25f)), 1.0f, 512.0f);
                    dyn_ui_text(ui, 0, &buf[k], 1, uw_font(ui, fpx), fpx, t->text, 0, DYN_UI_CENTER);
                }
            } else if (active_cell) {
                uw_rect(ui, uw_l(UW_FIXED(uw_hair(ui) * 2), UW_FIXED(uw_lh(ui))), t->accent);
            }
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
        if (shown_n)
            dyn_ui_close(ui);
        ui->last_id = id;
    }
    if (*changed && w) {
        memcpy(w->scratch, buf, (size_t)cur_n);
        w->scratch[cur_n] = 0;
        *out_n = (size_t)cur_n;
        return w->scratch;
    }
    *out_n = vn;
    return val;
}

// Proportional multi-segment horizontal bar with optional wrapping percentage legend.
void dyn_ui_w_segmented_bar(dyn_ui_t* ui, const char* s, size_t n, const dyn_ui_seg_item* segs, int count, double total, float height, int legend,
    dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    static const uint32_t pal[8] = { 0x3D7EFFFFu, 0x2EA043FFu, 0xD29922FFu, 0xF85149FFu, 0xA371F7FFu, 0x2DD4BFFFu, 0xF472B6FFu, 0xFB923CFFu };
    dyn_ui_id id = uw_id(ui, s, n);
    float bh = height > 0 ? height : uw_px(ui, 10);
    double sum = 0, denom;
    int k;
    dyn_ui_layout col = uw_l(width, UW_FIT);
    for (k = 0; k < count; k++)
        if (segs[k].value > 0 && isfinite(segs[k].value))
            sum += segs[k].value;
    denom = total > sum ? total : sum;
    col.dir = DYN_UI_COLUMN;
    col.gap = uw_px(ui, 6);
    dyn_ui_open(ui, id, &col, NULL);
    if (uw_shown(s, n))
        uw_text(ui, s, uw_shown(s, n), t->text_dim);
    {
        float pad = fmaxf(t->border_w, uw_hair(ui));
        float inner_h = fmaxf(2.0f, bh - 2.0f * pad);
        float seg_r = t->radius > 0 ? fminf(inner_h * 0.5f, uw_px(ui, 3)) : 0;
        float track_r = t->radius > 0 ? fminf(bh * 0.5f, seg_r + pad) : 0;
        dyn_ui_layout track = uw_l(UW_GROW(1), UW_FIXED(bh));
        dyn_ui_style ts = uw_s(t->frame, t->border, t->border_w, track_r);
        track.dir = DYN_UI_ROW;
        track.gap = uw_px(ui, 2);
        track.clip_x = track.clip_y = DYN_UI_CLIP_ONLY;
        uw_pad(&track, pad, pad);
        dyn_ui_open(ui, 0, &track, &ts);
        if (denom > 0) {
            for (k = 0; k < count; k++) {
                double v = segs[k].value;
                dyn_ui_layout sl;
                dyn_ui_style ss;
                if (!(v > 0) || !isfinite(v))
                    continue;
                sl = uw_l(UW_GROW((float)(v / denom)), UW_GROW(1));
                ss = uw_s(segs[k].color ? segs[k].color : pal[k % 8], 0, 0, seg_r);
                dyn_ui_open(ui, 0, &sl, &ss);
                dyn_ui_close(ui);
            }
            if (total > sum)
                uw_rect(ui, uw_l(UW_GROW((float)((total - sum) / denom)), UW_GROW(1)), 0);
        }
        dyn_ui_close(ui);
    }
    if (legend && count > 0) {
        dyn_ui_layout leg = uw_l(UW_GROW(1), UW_FIT);
        leg.dir = DYN_UI_ROW;
        leg.wrap = 1;
        leg.gap = uw_px(ui, 10);
        leg.align_y = DYN_UI_CENTER;
        dyn_ui_open(ui, 0, &leg, NULL);
        for (k = 0; k < count; k++) {
            uint32_t col_k = segs[k].color ? segs[k].color : pal[k % 8];
            double pct = denom > 0 && segs[k].value > 0 ? (segs[k].value / denom) * 100.0 : 0;
            char pb[16];
            int pn = snprintf(pb, sizeof(pb), "%.0f%%", pct);
            dyn_ui_layout item = uw_l(UW_FIT, UW_FIT);
            float dz = uw_px(ui, 8);
            dyn_ui_layout dl = uw_l(UW_FIXED(dz), UW_FIXED(dz));
            dyn_ui_style ds = uw_s(col_k, 0, 0, t->radius > 0 ? dz * 0.5f : 0);
            item.dir = DYN_UI_ROW;
            item.gap = uw_px(ui, 4);
            item.align_y = DYN_UI_CENTER;
            dyn_ui_open(ui, 0, &item, NULL);
            dyn_ui_open(ui, 0, &dl, &ds);
            dyn_ui_close(ui);
            if (segs[k].label_n)
                dyn_ui_w_text_ex(ui, segs[k].label, segs[k].label_n, t->text, 0, DYN_UI_TXT_CAPTION, DYN_UI_START);
            dyn_ui_w_text_ex(ui, pb, (size_t)pn, t->text_dim, 0, DYN_UI_TXT_CAPTION, DYN_UI_START);
            dyn_ui_close(ui);
        }
        dyn_ui_close(ui);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
}

// Read-only monospace token/command box with attached Copy button and timed "Copied" confirmation.
int dyn_ui_w_copy_field(dyn_ui_t* ui, const char* s, size_t n, const char* val, size_t vn, int masked, const char* btn_s, size_t btn_n,
    const char* copied_s, size_t copied_n, dyn_ui_size width)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    dyn_ui_id bid = uw_sub(id, 80);
    double* copied_until = dyn_ui_state(ui, uw_sub(id, 81), sizeof(double), NULL);
    int copied_active = copied_until && *copied_until > ui->now;
    int triggered = 0;
    dyn_ui_layout outer = uw_l(width, UW_FIT);
    dyn_ui_layout row = uw_l(UW_GROW(1), UW_FIT);
    dyn_ui_style rs = uw_s(t->frame, t->border, t->border_w, t->radius);
    outer.dir = DYN_UI_COLUMN;
    outer.gap = uw_px(ui, 3);
    dyn_ui_open(ui, id, &outer, NULL);
    if (uw_shown(s, n))
        uw_text(ui, s, uw_shown(s, n), t->text_dim);
    row.dir = DYN_UI_ROW;
    row.align_y = DYN_UI_CENTER;
    row.gap = 0;
    row.h.min = t->min_target;
    row.clip_x = DYN_UI_CLIP_ONLY;
    dyn_ui_open(ui, 0, &row, &rs);
    {
        dyn_ui_layout tv = uw_l(UW_GROW(1), UW_FIT);
        tv.w.min = 0;
        tv.clip_x = DYN_UI_CLIP_ONLY;
        uw_pad(&tv, t->pad_x, t->pad_y);
        dyn_ui_open(ui, 0, &tv, NULL);
        if (masked) {
            static const char dots[] = "****************";
            size_t dn = vn < 16 ? vn : 16;
            dyn_ui_text(ui, 0, dots, dn ? dn : 8, 0, roundf(t->font_px), t->text_dim, DYN_UI_TEXT_ELLIPSIS, DYN_UI_START);
        } else {
            dyn_ui_text(ui, 0, val, vn, 0, roundf(t->font_px), t->text, DYN_UI_TEXT_ELLIPSIS, DYN_UI_START);
        }
        dyn_ui_close(ui);
    }
    uw_rect(ui, uw_l(UW_FIXED(uw_hair(ui)), UW_GROW(1)), t->border);
    {
        uint32_t bits = dyn_ui_interact(ui, bid, DYN_UI_FOCUSABLE);
        if (uw_activated(ui, bid, bits)) {
            triggered = 1;
            if (ui->clip_set) {
                ui->clip_set(ui->clip_ud, val, vn);
            } else {
                char* cp = malloc(vn + 1);
                if (cp) {
                    if (vn)
                        memcpy(cp, val, vn);
                    cp[vn] = 0;
                    free(ui->clip);
                    ui->clip = cp;
                    ui->clip_n = vn;
                }
            }
            if (copied_until) {
                *copied_until = ui->now + 1.5;
                copied_active = 1;
                dyn_ui_wake_at(ui, ui->now + 1.5);
            }
        } else if (copied_active) {
            dyn_ui_wake_at(ui, *copied_until);
        }
        {
            uint32_t bg = copied_active ? uw_blend_rgba(t->panel, t->success, 48) : uw_fill(bits, t->button, t->button_hot, t->button_active);
            uint32_t fg = copied_active ? t->success : t->text;
            uint32_t bd = ui->focus == bid && ui->focus_visible ? t->accent : 0;
            dyn_ui_layout bl = uw_l(UW_FIT, UW_GROW(1));
            dyn_ui_style bs = uw_s(bg, bd, bd ? t->border_w : 0, 0);
            const char* lb = copied_active ? (copied_n ? copied_s : "Copied") : (btn_n ? btn_s : "Copy");
            size_t lbn = copied_active ? (copied_n ? copied_n : 6) : (btn_n ? btn_n : 4);
            bl.align_x = bl.align_y = DYN_UI_CENTER;
            bl.h.min = t->min_target;
            bl.interactive = 1;
            uw_pad(&bl, uw_px(ui, 10), t->pad_y);
            dyn_ui_open(ui, bid, &bl, &bs);
            uw_text(ui, lb, lbn, fg);
            dyn_ui_close(ui);
        }
    }
    dyn_ui_close(ui);
    dyn_ui_close(ui);
    ui->last_id = id;
    return triggered;
}

// Compact inline trend sparkline (decimated for large buffers) suitable for table cells and list rows.
void dyn_ui_w_sparkline(dyn_ui_t* ui, const char* s, size_t n, const double* values, int count, double lo, double hi, float width, float height,
    uint32_t color, int fill)
{
    const dyn_ui_theme* t = &ui->rt;
    dyn_ui_id id = uw_id(ui, s, n);
    float w = width > 0 ? width : uw_px(ui, 96);
    float h = height > 0 ? height : uw_px(ui, 24);
    uint32_t col = color ? color : t->accent;
    dyn_ui_layout bl = uw_l(UW_FIXED(w), UW_FIXED(h));
    double mn = lo, mx = hi, span;
    float pad = uw_px(ui, 2), iw = fmaxf(1.0f, w - 2 * pad), ih = fmaxf(1.0f, h - 2 * pad);
    int k, npts;
    dyn_ui_vertex pts[128];
    bl.clip_x = bl.clip_y = DYN_UI_CLIP_ONLY;
    dyn_ui_open(ui, id, &bl, NULL);
    if (count >= 2 && values) {
        if (!(mn < mx)) {
            mn = 1e300;
            mx = -1e300;
            for (k = 0; k < count; k++) {
                double v = values[k];
                if (!isfinite(v))
                    continue;
                if (v < mn)
                    mn = v;
                if (v > mx)
                    mx = v;
            }
            if (!(mn <= mx))
                mn = 0, mx = 1;
        }
        span = mx > mn ? mx - mn : 1.0;
        npts = count <= 128 ? count : 128;
        for (k = 0; k < npts; k++) {
            int idx = count <= 128 ? k : (int)((double)k * (double)(count - 1) / (double)(npts - 1));
            double v = isfinite(values[idx]) ? values[idx] : mn;
            double f = (v - mn) / span;
            if (f < 0)
                f = 0;
            if (f > 1)
                f = 1;
            pts[k].x = pad + iw * (float)k / (float)(npts - 1);
            pts[k].y = pad + ih * (float)(1.0 - f);
        }
        if (fill) {
            dyn_ui_vertex area[127 * 6];
            uint32_t av = 0;
            float base_y = pad + ih;
            for (k = 0; k + 1 < npts; k++) {
                dyn_ui_vertex* q = area + av;
                q[0] = pts[k];
                q[1] = pts[k + 1];
                q[2].x = pts[k + 1].x, q[2].y = base_y;
                q[3] = pts[k];
                q[4] = q[2];
                q[5].x = pts[k].x, q[5].y = base_y;
                av += 6;
            }
            if (av)
                dyn_ui_triangles(ui, area, av, uw_with_alpha(col, 48));
        }
        dyn_ui_canvas_polyline(ui, pts, npts, col, uw_hair(ui) * 1.5f);
    }
    dyn_ui_close(ui);
    ui->last_id = id;
}
