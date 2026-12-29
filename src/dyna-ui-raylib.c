#include "cutils.h"
#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_UI) && defined(CONFIG_RAYLIB)

#include <limits.h>
#include <math.h>
#include <raylib.h>
#include <rlgl.h>
#include <stddef.h>
#include <string.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include "dyna-ui-backend.h"

#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define DYN_RLB_TOUCH 1
#endif

#define RLB_MAX_IMAGES 4096
#define RLB_CHUNK 3072

typedef struct {
    float x, y, u, v;
    uint8_t r, g, b, a;
} rlb_vtx;

_Static_assert(sizeof(rlb_vtx) == 20, "rlb_vtx must be tightly packed 20-byte GPU vertex");

typedef struct {
    Texture2D atlas;
    int atlas_h, atlas_synced_shelf;
    uint32_t atlas_ver, atlas_reset_gen;
    Texture2D img[RLB_MAX_IMAGES];
    uint32_t img_ver[RLB_MAX_IMAGES];
    uint8_t* conv;
    size_t conv_cap;
    rlb_vtx* vbuf;
    size_t vbuf_cap;
    uint16_t* ibuf;
    size_t ibuf_cap;
    unsigned int vao, vbo, ebo;
    size_t vbo_cap, ebo_cap;
    uint64_t gpu_serial;
    size_t gpu_nv, gpu_ni;
    int vao_inited, vao_dirty;
    int touch_down;
    float last_x, last_y;
    int polled;
    int dirty;
    float density;
    int fw, fh;
    dyn_ui_t* ui;
} rlb;

static const struct {
    int rl;
    int ui;
} rlb_keys[] = {
    { KEY_LEFT, DYN_UI_KEY_LEFT },
    { KEY_RIGHT, DYN_UI_KEY_RIGHT },
    { KEY_UP, DYN_UI_KEY_UP },
    { KEY_DOWN, DYN_UI_KEY_DOWN },
    { KEY_HOME, DYN_UI_KEY_HOME },
    { KEY_END, DYN_UI_KEY_END },
    { KEY_BACKSPACE, DYN_UI_KEY_BACKSPACE },
    { KEY_DELETE, DYN_UI_KEY_DELETE },
    { KEY_ENTER, DYN_UI_KEY_RETURN },
    { KEY_KP_ENTER, DYN_UI_KEY_RETURN },
    { KEY_TAB, DYN_UI_KEY_TAB },
    { KEY_ESCAPE, DYN_UI_KEY_ESCAPE },
    { KEY_PAGE_UP, DYN_UI_KEY_PAGEUP },
    { KEY_PAGE_DOWN, DYN_UI_KEY_PAGEDOWN },
    { KEY_A, DYN_UI_KEY_A },
    { KEY_C, DYN_UI_KEY_C },
    { KEY_V, DYN_UI_KEY_V },
    { KEY_X, DYN_UI_KEY_X },
    { KEY_Y, DYN_UI_KEY_Y },
    { KEY_Z, DYN_UI_KEY_Z },
    { KEY_SPACE, DYN_UI_KEY_SPACE },
};

static int rlb_mods(void)
{
    return ((IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)) ? DYN_UI_MOD_SHIFT : 0)
        | ((IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) ? DYN_UI_MOD_CTRL : 0)
        | ((IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) ? DYN_UI_MOD_ALT : 0)
        | ((IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER)) ? DYN_UI_MOD_SUPER : 0);
}

static void rlb_input(rlb* b)
{
    dyn_ui_pointer p;
    size_t k;
    int mods = -1, cp;
    char u8[8];
    memset(&p, 0, sizeof(p));
    p.time = GetTime();
#ifdef DYN_RLB_TOUCH
    if (GetTouchPointCount() > 0) {
        Vector2 t = GetTouchPosition(0);
        p.x = t.x * b->density;
        p.y = t.y * b->density;
        p.buttons = 1;
        b->touch_down = 1;
    } else {
        p.x = b->last_x;
        p.y = b->last_y;
        b->touch_down = 0;
    }
    p.kind = DYN_UI_POINTER_TOUCH;
#else
    {
        Vector2 m = GetMousePosition(), w = GetMouseWheelMoveV();
        p.x = m.x * b->density;
        p.y = m.y * b->density;
        p.buttons = (IsMouseButtonDown(MOUSE_BUTTON_LEFT) ? 1u : 0u) | (IsMouseButtonDown(MOUSE_BUTTON_RIGHT) ? 2u : 0u)
            | (IsMouseButtonDown(MOUSE_BUTTON_MIDDLE) ? 4u : 0u);
        p.wheel_x = w.x;
        p.wheel_y = w.y;
        p.kind = DYN_UI_POINTER_MOUSE;
    }
#endif
    b->last_x = p.x;
    b->last_y = p.y;
    dyn_ui_input_pointer(b->ui, &p);
    for (k = 0; k < countof(rlb_keys); k++) {
        if (IsKeyPressed(rlb_keys[k].rl) || IsKeyPressedRepeat(rlb_keys[k].rl)) {
            if (mods < 0)
                mods = rlb_mods();
            dyn_ui_input_key(b->ui, rlb_keys[k].ui, 1, mods);
        }
        if (IsKeyReleased(rlb_keys[k].rl)) {
            if (mods < 0)
                mods = rlb_mods();
            dyn_ui_input_key(b->ui, rlb_keys[k].ui, 0, mods);
        }
    }
    while ((cp = GetCharPressed()) > 0) {
        int n = 0;
        const char* s = CodepointToUTF8(cp, &n);
        if (n > 0 && n <= 4) {
            memcpy(u8, s, (size_t)n);
            dyn_ui_input_text(b->ui, u8, (size_t)n);
        }
    }
}

static const char* rlb_clip_get(void* ud, size_t* n)
{
    const char* s = GetClipboardText();
    (void)ud;
    *n = s ? strlen(s) : 0;
    return s;
}

static void rlb_clip_set(void* ud, const char* s, size_t n)
{
    char* c = dyn_nat_malloc(n + 1);
    (void)ud;
    if (!c)
        return;
    memcpy(c, s, n);
    c[n] = 0;
    SetClipboardText(c);
    dyn_nat_free(c);
}

static int rlb_check(JSContext* ctx, JSValueConst target, int* in_frame)
{
    int rc = dyn_raylib_target(ctx, target, in_frame);
    if (rc == 0)
        JS_ThrowTypeError(ctx, "dyna:ui: the Context target is no longer a dyna:raylib Window");
    return rc == 1 ? 0 : -1;
}

static int rlb_begin(void* be, JSContext* ctx, JSValueConst target, dyn_ui_t* ui, dyn_uib_view* view)
{
    rlb* b = be;
    int in_frame = 0, sw, rw;
    Vector2 dpi;
    (void)ui;
    if (rlb_check(ctx, target, &in_frame))
        return -1;
    if (!b->polled && !in_frame)
        PollInputEvents();
    b->polled = 0;
    sw = GetScreenWidth();
    rw = GetRenderWidth();
    b->density = sw > 0 && rw > 0 ? (float)rw / (float)sw : 1;
    rlb_input(b);
    b->fw = rw;
    b->fh = GetRenderHeight();
    if (b->fw < 1 || b->fh < 1) {
        JS_ThrowTypeError(ctx, "dyna:ui: the raylib window has no drawable area");
        return -1;
    }
    view->w = (float)b->fw;
    view->h = (float)b->fh;
    view->density = b->density;
    dpi = GetWindowScaleDPI();
    view->scale = dpi.x > 0 ? dpi.x : b->density;
    memset(view->insets, 0, sizeof(view->insets));
#ifdef DYN_RLB_TOUCH
    view->touch = 1;
#else
    view->touch = 0;
#endif
    return 0;
}

static Texture2D rlb_texture(const uint8_t* rgba, int w, int h)
{
    Image im;
    im.data = (void*)(uintptr_t)rgba;
    im.width = w;
    im.height = h;
    im.mipmaps = 1;
    im.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    return LoadTextureFromImage(im);
}

// Uploads only the newly packed glyph shelf rows via UpdateTextureRec; full upload only on resize/reset.
// Cross-ref: src/core/dyn-ui.c dyn_ui_atlas_band tracks shelf_y and atlas_reset_gen.
static int rlb_sync_atlas(rlb* b, dyn_ui_t* ui)
{
    dyn_ui_atlas_view a = dyn_ui_atlas(ui);
    uint32_t rgen = 0;
    int shelf_y = 0, used_h = a.height, y0 = 0, nh, full = 0;
    size_t px, i;
    if (b->atlas.id && b->atlas_ver == a.version && b->atlas_h == a.height)
        return 0;
    dyn_ui_atlas_band(ui, &rgen, &shelf_y, &used_h);
    if (!b->atlas.id || b->atlas_h != a.height || b->atlas_reset_gen != rgen) {
        full = 1;
        b->atlas_reset_gen = rgen;
        b->atlas_synced_shelf = 0;
    } else {
        y0 = b->atlas_synced_shelf < shelf_y ? b->atlas_synced_shelf : shelf_y;
        if (y0 < 0 || y0 >= used_h)
            y0 = used_h > 0 ? used_h - 1 : 0;
    }
    nh = full ? a.height : used_h - y0;
    if (nh < 1)
        nh = 1;
    if (y0 + nh > a.height)
        nh = a.height - y0;
    px = (size_t)a.width * (size_t)nh;
    if (px * 4 > b->conv_cap) {
        uint8_t* c = dyn_nat_realloc(b->conv, px * 4);
        if (!c)
            return -1;
        b->conv = c;
        b->conv_cap = px * 4;
    }
    {
        const uint8_t* src = a.pixels + (size_t)y0 * (size_t)a.width;
        uint32_t* dst32 = (uint32_t*)(void*)b->conv;
        for (i = 0; i < px; i++) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
            dst32[i] = 0xFFFFFF00u | (uint32_t)src[i];
#else
            dst32[i] = 0x00FFFFFFu | ((uint32_t)src[i] << 24);
#endif
        }
    }
    if (!full) {
        Rectangle rr = { 0, (float)y0, (float)a.width, (float)nh };
        UpdateTextureRec(b->atlas, rr, b->conv);
    } else {
        if (b->atlas.id)
            UnloadTexture(b->atlas);
        b->atlas = rlb_texture(b->conv, a.width, a.height);
        b->atlas_h = a.height;
        if (!b->atlas.id)
            return -1;
        SetTextureFilter(b->atlas, TEXTURE_FILTER_POINT);
    }
    b->atlas_ver = a.version;
    b->atlas_synced_shelf = shelf_y;
    return 0;
}

static unsigned int rlb_image(rlb* b, dyn_ui_t* ui, uint32_t id)
{
    int w, h;
    const uint8_t* px;
    uint32_t ver = dyn_ui_image_version(ui, id);
    if (id == 0 || id >= RLB_MAX_IMAGES || !ver)
        return 0;
    if (b->img[id].id && b->img_ver[id] == ver)
        return b->img[id].id;
    px = dyn_ui_image_pixels(ui, id, &w, &h);
    if (!px)
        return 0;
    if (b->img[id].id && b->img[id].width == w && b->img[id].height == h)
        UpdateTexture(b->img[id], px);
    else {
        if (b->img[id].id)
            UnloadTexture(b->img[id]);
        b->img[id] = rlb_texture(px, w, h);
        if (!b->img[id].id)
            return 0;
        SetTextureFilter(b->img[id], TEXTURE_FILTER_POINT);
    }
    b->img_ver[id] = ver;
    return b->img[id].id;
}

static Matrix rlb_mat_mul(Matrix l, Matrix r)
{
    Matrix o;
    o.m0 = l.m0 * r.m0 + l.m1 * r.m4 + l.m2 * r.m8 + l.m3 * r.m12;
    o.m1 = l.m0 * r.m1 + l.m1 * r.m5 + l.m2 * r.m9 + l.m3 * r.m13;
    o.m2 = l.m0 * r.m2 + l.m1 * r.m6 + l.m2 * r.m10 + l.m3 * r.m14;
    o.m3 = l.m0 * r.m3 + l.m1 * r.m7 + l.m2 * r.m11 + l.m3 * r.m15;
    o.m4 = l.m4 * r.m0 + l.m5 * r.m4 + l.m6 * r.m8 + l.m7 * r.m12;
    o.m5 = l.m4 * r.m1 + l.m5 * r.m5 + l.m6 * r.m9 + l.m7 * r.m13;
    o.m6 = l.m4 * r.m2 + l.m5 * r.m6 + l.m6 * r.m10 + l.m7 * r.m14;
    o.m7 = l.m4 * r.m3 + l.m5 * r.m7 + l.m6 * r.m11 + l.m7 * r.m15;
    o.m8 = l.m8 * r.m0 + l.m9 * r.m4 + l.m10 * r.m8 + l.m11 * r.m12;
    o.m9 = l.m8 * r.m1 + l.m9 * r.m5 + l.m10 * r.m9 + l.m11 * r.m13;
    o.m10 = l.m8 * r.m2 + l.m9 * r.m6 + l.m10 * r.m10 + l.m11 * r.m14;
    o.m11 = l.m8 * r.m3 + l.m9 * r.m7 + l.m10 * r.m11 + l.m11 * r.m15;
    o.m12 = l.m12 * r.m0 + l.m13 * r.m4 + l.m14 * r.m8 + l.m15 * r.m12;
    o.m13 = l.m12 * r.m1 + l.m13 * r.m5 + l.m14 * r.m9 + l.m15 * r.m13;
    o.m14 = l.m12 * r.m2 + l.m13 * r.m6 + l.m14 * r.m10 + l.m15 * r.m14;
    o.m15 = l.m12 * r.m3 + l.m13 * r.m7 + l.m14 * r.m11 + l.m15 * r.m15;
    return o;
}

static void rlb_bind_attribs(unsigned int vbo, unsigned int ebo, int pos_loc, int uv_loc, int col_loc)
{
    rlEnableVertexBuffer(vbo);
    rlEnableVertexAttribute((unsigned int)pos_loc);
    rlSetVertexAttribute((unsigned int)pos_loc, 2, RL_FLOAT, false, (int)sizeof(rlb_vtx), (int)offsetof(rlb_vtx, x));
    rlEnableVertexAttribute((unsigned int)uv_loc);
    rlSetVertexAttribute((unsigned int)uv_loc, 2, RL_FLOAT, false, (int)sizeof(rlb_vtx), (int)offsetof(rlb_vtx, u));
    rlEnableVertexAttribute((unsigned int)col_loc);
    rlSetVertexAttribute((unsigned int)col_loc, 4, RL_UNSIGNED_BYTE, true, (int)sizeof(rlb_vtx), (int)offsetof(rlb_vtx, r));
    rlEnableVertexBufferElement(ebo);
}

static int rlb_upload_bufs(rlb* b, const dyn_ui_gvertex* v, size_t vmin, size_t cnv, const uint32_t* idx, size_t cstart, size_t cni)
{
    size_t j;
    if (cnv > 65535u || cni > (size_t)INT_MAX / sizeof(uint16_t))
        return -1;
    if (cnv > b->vbuf_cap) {
        size_t nc = b->vbuf_cap ? b->vbuf_cap : 1024;
        rlb_vtx* nb_v;
        while (nc < cnv)
            nc *= 2;
        if (nc > 65535u)
            nc = 65535u;
        nb_v = dyn_nat_realloc(b->vbuf, nc * sizeof(rlb_vtx));
        if (!nb_v)
            return -1;
        b->vbuf = nb_v;
        b->vbuf_cap = nc;
    }
    if (cni > b->ibuf_cap) {
        size_t nc = b->ibuf_cap ? b->ibuf_cap : 2048;
        uint16_t* nb_i;
        while (nc < cni)
            nc *= 2;
        nb_i = dyn_nat_realloc(b->ibuf, nc * sizeof(uint16_t));
        if (!nb_i)
            return -1;
        b->ibuf = nb_i;
        b->ibuf_cap = nc;
    }
    for (j = 0; j < cnv; j++) {
        const dyn_ui_gvertex* src = &v[vmin + j];
        uint32_t c = src->color;
        b->vbuf[j].x = src->x;
        b->vbuf[j].y = src->y;
        b->vbuf[j].u = src->u;
        b->vbuf[j].v = src->v;
        b->vbuf[j].r = (uint8_t)(c >> 24);
        b->vbuf[j].g = (uint8_t)(c >> 16);
        b->vbuf[j].b = (uint8_t)(c >> 8);
        b->vbuf[j].a = (uint8_t)c;
    }
    if (vmin == 0) {
        for (j = 0; j < cni; j++)
            b->ibuf[j] = (uint16_t)idx[cstart + j];
    } else {
        uint32_t base = (uint32_t)vmin;
        for (j = 0; j < cni; j++)
            b->ibuf[j] = (uint16_t)(idx[cstart + j] - base);
    }
    if (!b->vbo || cnv > b->vbo_cap) {
        size_t nc = b->vbo_cap ? b->vbo_cap : 1024;
        while (nc < cnv)
            nc *= 2;
        if (nc > 65535u)
            nc = 65535u;
        if (b->vbo)
            rlUnloadVertexBuffer(b->vbo);
        b->vbo = rlLoadVertexBuffer(NULL, (int)(nc * sizeof(rlb_vtx)), true);
        b->vbo_cap = b->vbo ? nc : 0;
        b->vao_dirty = 1;
    }
    if (!b->ebo || cni > b->ebo_cap) {
        size_t nc = b->ebo_cap ? b->ebo_cap : 2048;
        while (nc < cni)
            nc *= 2;
        if (b->ebo)
            rlUnloadVertexBuffer(b->ebo);
        b->ebo = rlLoadVertexBufferElement(NULL, (int)(nc * sizeof(uint16_t)), true);
        b->ebo_cap = b->ebo ? nc : 0;
        b->vao_dirty = 1;
    }
    if (!b->vbo || !b->ebo)
        return -1;
    rlUpdateVertexBuffer(b->vbo, b->vbuf, (int)(cnv * sizeof(rlb_vtx)), 0);
    rlUpdateVertexBufferElements(b->ebo, b->ibuf, (int)(cni * sizeof(uint16_t)), 0);
    rlDisableVertexBuffer();
    rlDisableVertexBufferElement();
    return 0;
}

// Indexed VBO+EBO GPU path (GL 3.3 and GLES 2.0 via 16-bit rlDrawVertexArrayElements).
// Reuses GPU buffers across unchanged frames (dyn_ui_tess_serial), scales density in MVP,
// and chunks frames exceeding 65,535 vertices via triangle-aligned vertex rebasing.
static int rlb_draw_indexed(rlb* b, dyn_ui_t* ui, const dyn_ui_gvertex* v, size_t nv, const uint32_t* idx, size_t ni,
    const dyn_ui_batch* bt, size_t nb, float d)
{
    unsigned int sh = rlGetShaderIdDefault();
    int* locs = rlGetShaderLocsDefault();
    int pos_loc, uv_loc, col_loc, mvp_loc, diff_loc, map_loc;
    uint64_t tser;
    int chunked, using_vao = 0, scissor_on = 0, scissor_valid = 0;
    int sx = 0, sy = 0, sw = 0, shh = 0;
    unsigned int cur_tex = 0;
    Matrix mvp;
    size_t i;
    if (nv == 0 || ni == 0 || nb == 0)
        return 1;
    if (!sh || !locs)
        return 0;
    pos_loc = locs[RL_SHADER_LOC_VERTEX_POSITION];
    uv_loc = locs[RL_SHADER_LOC_VERTEX_TEXCOORD01];
    col_loc = locs[RL_SHADER_LOC_VERTEX_COLOR];
    mvp_loc = locs[RL_SHADER_LOC_MATRIX_MVP];
    diff_loc = locs[RL_SHADER_LOC_COLOR_DIFFUSE];
    map_loc = locs[RL_SHADER_LOC_MAP_DIFFUSE];
    if (pos_loc < 0 || uv_loc < 0 || col_loc < 0 || mvp_loc < 0)
        return 0;
    chunked = nv > 65535u || ni > (size_t)INT_MAX / sizeof(uint16_t);
    if (chunked) {
        // Pre-validate that every triangle spans < 65,535 vertices so chunking never leaves a partial frame.
        size_t k;
        for (i = 0; i < nb; i++) {
            uint32_t end = bt[i].first + (bt[i].count / 3u) * 3u;
            for (k = bt[i].first; k < end; k += 3) {
                uint32_t i0 = idx[k], i1 = idx[k + 1], i2 = idx[k + 2];
                uint32_t lo = i0 < i1 ? (i0 < i2 ? i0 : i2) : (i1 < i2 ? i1 : i2);
                uint32_t hi = i0 > i1 ? (i0 > i2 ? i0 : i2) : (i1 > i2 ? i1 : i2);
                if (hi - lo >= 65535u)
                    return 0;
            }
        }
    }
    for (i = 0; i < nb; i++)
        if (bt[i].texture != DYN_UI_TEX_ATLAS && bt[i].count > 0)
            (void)rlb_image(b, ui, bt[i].texture);
    if (!chunked) {
        tser = dyn_ui_tess_serial(ui);
        if (!b->vbo || !b->ebo || tser == 0 || b->gpu_serial != tser || b->gpu_nv != nv || b->gpu_ni != ni) {
            if (rlb_upload_bufs(b, v, 0, nv, idx, 0, ni))
                return 0;
            b->gpu_serial = tser;
            b->gpu_nv = nv;
            b->gpu_ni = ni;
        }
    } else {
        b->gpu_serial = 0;
    }
    if (!b->vao_inited) {
        b->vao = rlLoadVertexArray();
        b->vao_inited = 1;
        b->vao_dirty = 1;
    }
    rlEnableShader(sh);
    mvp = rlb_mat_mul(rlGetMatrixModelview(), rlGetMatrixProjection());
    if (d != 1.0f) {
        float inv_d = 1.0f / d;
        mvp.m0 *= inv_d;
        mvp.m1 *= inv_d;
        mvp.m2 *= inv_d;
        mvp.m3 *= inv_d;
        mvp.m4 *= inv_d;
        mvp.m5 *= inv_d;
        mvp.m6 *= inv_d;
        mvp.m7 *= inv_d;
    }
    rlSetUniformMatrix(mvp_loc, mvp);
    if (diff_loc >= 0) {
        static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        rlSetUniform(diff_loc, white, RL_SHADER_UNIFORM_VEC4, 1);
    }
    if (map_loc >= 0) {
        int slot = 0;
        rlSetUniform(map_loc, &slot, RL_SHADER_UNIFORM_INT, 1);
    }
    rlActiveTextureSlot(0);
    if (!chunked) {
        if (b->vao && rlEnableVertexArray(b->vao)) {
            using_vao = 1;
            if (b->vao_dirty) {
                rlb_bind_attribs(b->vbo, b->ebo, pos_loc, uv_loc, col_loc);
                b->vao_dirty = 0;
            }
        } else {
            rlb_bind_attribs(b->vbo, b->ebo, pos_loc, uv_loc, col_loc);
        }
    }
    for (i = 0; i < nb; i++) {
        unsigned int tex = bt[i].texture == DYN_UI_TEX_ATLAS ? b->atlas.id
                                                             : (bt[i].texture < RLB_MAX_IMAGES ? b->img[bt[i].texture].id : 0);
        int cx, cy, cw, ch, full_clip;
        if (!tex || bt[i].count == 0)
            continue;
        cx = (int)bt[i].clip.x;
        cy = (int)bt[i].clip.y;
        cw = (int)bt[i].clip.w;
        ch = (int)bt[i].clip.h;
        full_clip = cx <= 0 && cy <= 0 && cw >= b->fw && ch >= b->fh;
        if (full_clip) {
            if (scissor_on) {
                rlDisableScissorTest();
                scissor_on = 0;
            }
        } else {
            int ry = b->fh - (int)(bt[i].clip.y + bt[i].clip.h);
            if (!scissor_on) {
                rlEnableScissorTest();
                scissor_on = 1;
            }
            if (!scissor_valid || cx != sx || ry != sy || cw != sw || ch != shh) {
                rlScissor(cx, ry, cw, ch);
                sx = cx;
                sy = ry;
                sw = cw;
                shh = ch;
                scissor_valid = 1;
            }
        }
        if (tex != cur_tex) {
            rlEnableTexture(tex);
            cur_tex = tex;
        }
        if (!chunked) {
            rlDrawVertexArrayElements(0, (int)bt[i].count, (const void*)(uintptr_t)((size_t)bt[i].first * sizeof(uint16_t)));
        } else {
            size_t pos = bt[i].first, end = (size_t)bt[i].first + (size_t)(bt[i].count / 3u) * 3u;
            while (pos < end) {
                size_t cstart = pos;
                uint32_t i0 = idx[pos], i1 = idx[pos + 1], i2 = idx[pos + 2];
                uint32_t vmin = i0 < i1 ? (i0 < i2 ? i0 : i2) : (i1 < i2 ? i1 : i2);
                uint32_t vmax = i0 > i1 ? (i0 > i2 ? i0 : i2) : (i1 > i2 ? i1 : i2);
                pos += 3;
                while (pos < end && (pos - cstart + 3) <= (size_t)INT_MAX / sizeof(uint16_t)) {
                    uint32_t a0 = idx[pos], a1 = idx[pos + 1], a2 = idx[pos + 2];
                    uint32_t tmin = a0 < a1 ? (a0 < a2 ? a0 : a2) : (a1 < a2 ? a1 : a2);
                    uint32_t tmax = a0 > a1 ? (a0 > a2 ? a0 : a2) : (a1 > a2 ? a1 : a2);
                    uint32_t nmin = tmin < vmin ? tmin : vmin;
                    uint32_t nmax = tmax > vmax ? tmax : vmax;
                    if (nmax - nmin >= 65535u)
                        break;
                    vmin = nmin;
                    vmax = nmax;
                    pos += 3;
                }
                if (rlb_upload_bufs(b, v, vmin, (size_t)(vmax - vmin) + 1u, idx, cstart, pos - cstart))
                    break;
                if (b->vao && rlEnableVertexArray(b->vao)) {
                    if (b->vao_dirty) {
                        rlb_bind_attribs(b->vbo, b->ebo, pos_loc, uv_loc, col_loc);
                        b->vao_dirty = 0;
                    }
                    rlDrawVertexArrayElements(0, (int)(pos - cstart), NULL);
                    rlDisableVertexArray();
                } else {
                    rlb_bind_attribs(b->vbo, b->ebo, pos_loc, uv_loc, col_loc);
                    rlDrawVertexArrayElements(0, (int)(pos - cstart), NULL);
                    rlDisableVertexAttribute((unsigned int)pos_loc);
                    rlDisableVertexAttribute((unsigned int)uv_loc);
                    rlDisableVertexAttribute((unsigned int)col_loc);
                    rlDisableVertexBuffer();
                    rlDisableVertexBufferElement();
                }
            }
        }
    }
    if (scissor_on)
        rlDisableScissorTest();
    rlDisableTexture();
    if (!chunked) {
        if (using_vao) {
            rlDisableVertexArray();
        } else {
            rlDisableVertexAttribute((unsigned int)pos_loc);
            rlDisableVertexAttribute((unsigned int)uv_loc);
            rlDisableVertexAttribute((unsigned int)col_loc);
            rlDisableVertexBuffer();
            rlDisableVertexBufferElement();
        }
    }
    rlDisableShader();
    return 1;
}

static int rlb_draw(void* be, JSContext* ctx, JSValueConst target, dyn_ui_t* ui, int changed, int present, uint32_t clear)
{
    rlb* b = be;
    const dyn_ui_gvertex* v;
    const uint32_t* idx;
    const dyn_ui_batch* bt;
    size_t nv, ni, nb, i;
    int in_frame = 0, blend;
    float d = b->density > 0 ? b->density : 1;
    if (rlb_check(ctx, target, &in_frame))
        return -1;
    if (dyn_raylib_texture_height() > 0)
        d = 1;
    if (present && in_frame) {
        JS_ThrowTypeError(ctx, "dyna:ui: frame() on a presenting raylib Context runs outside rl.frame(); use { present: false } to draw inside it");
        return -1;
    }
    if (!present && !in_frame) {
        JS_ThrowTypeError(ctx, "dyna:ui: a { present: false } raylib Context draws inside rl.frame() or RenderTexture#draw()");
        return -1;
    }
    if (present && !changed && !b->dirty && !IsWindowResized())
        return 0;
    b->dirty = 0;
    if (dyn_ui_tessellate(ui, &v, &nv, &idx, &ni, &bt, &nb)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (rlb_sync_atlas(b, ui)) {
        JS_ThrowInternalError(ctx, "dyna:ui: the glyph atlas texture could not be created");
        return -1;
    }
    if (present) {
        BeginDrawing();
        ClearBackground((Color) { (unsigned char)(clear >> 24), (unsigned char)(clear >> 16), (unsigned char)(clear >> 8), (unsigned char)clear });
    }
    rlDrawRenderBatchActive();
    blend = dyn_raylib_blend_mode();
    if (blend == BLEND_ALPHA) {
        rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ONE, RL_ONE_MINUS_SRC_ALPHA, RL_FUNC_ADD, RL_FUNC_ADD);
        rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
    }
    rlDisableBackfaceCulling();
    if (!rlb_draw_indexed(b, ui, v, nv, idx, ni, bt, nb, d)) {
        float inv_d = 1.0f / d;
        for (i = 0; i < nb; i++) {
            unsigned int tex = bt[i].texture == DYN_UI_TEX_ATLAS ? b->atlas.id : rlb_image(b, ui, bt[i].texture);
            uint32_t k;
            if (!tex || bt[i].count == 0)
                continue;
            rlEnableScissorTest();
            rlScissor((int)bt[i].clip.x, b->fh - (int)(bt[i].clip.y + bt[i].clip.h), (int)bt[i].clip.w, (int)bt[i].clip.h);
            rlSetTexture(tex);
            for (k = 0; k < bt[i].count; k += RLB_CHUNK) {
                uint32_t e = k + RLB_CHUNK < bt[i].count ? k + RLB_CHUNK : bt[i].count, j;
                rlCheckRenderBatchLimit((int)(e - k));
                rlBegin(RL_TRIANGLES);
                for (j = k; j < e; j++) {
                    const dyn_ui_gvertex* q = &v[idx[bt[i].first + j]];
                    rlColor4ub((unsigned char)(q->color >> 24), (unsigned char)(q->color >> 16), (unsigned char)(q->color >> 8), (unsigned char)q->color);
                    rlTexCoord2f(q->u, q->v);
                    rlVertex2f(q->x * inv_d, q->y * inv_d);
                }
                rlEnd();
            }
            rlDrawRenderBatchActive();
            rlSetTexture(0);
        }
        rlDisableScissorTest();
    }
    rlEnableBackfaceCulling();
    if (blend == BLEND_ALPHA)
        rlSetBlendMode(RL_BLEND_ALPHA);
    if (present) {
        EndDrawing();
        b->polled = 1;
    }
    return 1;
}

static void rlb_idle(void* be, double seconds)
{
    (void)be;
    if (seconds > 0)
        WaitTime(seconds < 1.0 / 60 ? seconds : 1.0 / 60);
}

static void rlb_release(void* be, JSValueConst target)
{
    rlb* b = be;
    size_t i;
    if (dyn_raylib_window_alive(target)) {
        if (b->atlas.id)
            UnloadTexture(b->atlas);
        for (i = 0; i < RLB_MAX_IMAGES; i++)
            if (b->img[i].id)
                UnloadTexture(b->img[i]);
        if (b->vao)
            rlUnloadVertexArray(b->vao);
        if (b->vbo)
            rlUnloadVertexBuffer(b->vbo);
        if (b->ebo)
            rlUnloadVertexBuffer(b->ebo);
    }
    dyn_nat_free(b->vbuf);
    dyn_nat_free(b->ibuf);
    dyn_nat_free(b->conv);
    dyn_nat_free(b);
}

static const dyn_uib_ops rlb_ops = { rlb_begin, rlb_draw, rlb_idle, rlb_release, "raylib" };

void* dyn_uib_raylib_attach(JSContext* ctx, JSValueConst target, dyn_ui_t* ui, const dyn_uib_ops** ops)
{
    int in_frame = 0, rc = dyn_raylib_target(ctx, target, &in_frame);
    rlb* b;
    if (rc <= 0)
        return NULL;
    b = dyn_nat_calloc(1, sizeof(*b));
    if (!b) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    b->ui = ui;
    b->density = 1;
    b->dirty = 1;
    dyn_ui_set_clipboard(ui, rlb_clip_get, rlb_clip_set, b);
    *ops = &rlb_ops;
    return b;
}

#endif
