#if defined(DVEC_SWAR)
#define DVK(name) simd_swar_##name
#define DVK_SHORT(name) simd_scalar_##name
#define DVK_LINK
#else
#define DVK(name) dvk_##name
#define DVK_SHORT(name) simd_swar_##name
#define DVK_LINK static
#endif

#define DVK_AT(bits) ((size_t)(dyn_ctz64(bits) >> DV_SHIFT))

#if DV_W > 8
#define DVK_UNROLL(HIT, JOIN, FLIP)                                          \
    for (; i + 4 * DV_W <= n; i += 4 * DV_W) {                               \
        dv_t a0 = dv_load(p + i), a1 = dv_load(p + i + DV_W);                \
        dv_t a2 = dv_load(p + i + 2 * DV_W), a3 = dv_load(p + i + 3 * DV_W); \
        dv_m m0 = HIT(a0), m1 = HIT(a1), m2 = HIT(a2), m3 = HIT(a3);         \
        if (dv_bits(JOIN(JOIN(m0, m1), JOIN(m2, m3))) != (FLIP))             \
            break;                                                           \
    }
#else
#define DVK_UNROLL(HIT, JOIN, FLIP)                           \
    for (; i + 2 * DV_W <= n; i += 2 * DV_W) {                \
        dv_t a0 = dv_load(p + i), a1 = dv_load(p + i + DV_W); \
        dv_m m0 = HIT(a0), m1 = HIT(a1);                      \
        if (dv_bits(JOIN(m0, m1)) != (FLIP))                  \
            break;                                            \
    }
#endif

#define DVK_SCAN(HIT, JOIN, FLIP)        \
    size_t i = DV_W;                     \
    uint64_t b;                          \
    {                                    \
        dv_t a0 = dv_load(p);            \
        b = dv_bits(HIT(a0)) ^ (FLIP);   \
        if (b)                           \
            return DVK_AT(b);            \
    }                                    \
    DVK_UNROLL(HIT, JOIN, FLIP)          \
    for (; i + DV_W <= n; i += DV_W) {   \
        dv_t a0 = dv_load(p + i);        \
        b = dv_bits(HIT(a0)) ^ (FLIP);   \
        if (b)                           \
            return i + DVK_AT(b);        \
    }                                    \
    if (i < n) {                         \
        dv_t a0 = dv_load(p + n - DV_W); \
        b = dv_bits(HIT(a0)) ^ (FLIP);   \
        if (b)                           \
            return n - DV_W + DVK_AT(b); \
    }                                    \
    return n

#define DVK_HIGH(v) dv_lt(k7f, v)
#define DVK_NONPRINT(v) dv_lt(k5e, dv_sub(v, k20))
#define DVK_JSON(v) dv_mor(dv_mor(dv_lt(v, k20), dv_eq(v, kq)), dv_eq(v, kbs))
#define DVK_HTML(v) \
    dv_mor(dv_mor(dv_eq(dv_vor(v, k02), kgt), dv_eq(dv_vor(v, k01), kap)), dv_eq(v, kq))
#define DVK_IN4(v) \
    dv_mor(dv_mor(dv_eq(v, s0), dv_eq(v, s1)), dv_mor(dv_eq(v, s2), dv_eq(v, s3)))
DVK_LINK DV_TARGET size_t DVK(ascii_prefix)(const uint8_t* p, size_t n)
{
    if (n < DV_W)
        return DVK_SHORT(ascii_prefix)(p, n);
    const dv_t k7f = dv_set1(0x7f);
    DVK_SCAN(DVK_HIGH, dv_mor, 0);
}

DVK_LINK DV_TARGET size_t DVK(printable_run)(const uint8_t* p, size_t n)
{
    if (n < DV_W)
        return DVK_SHORT(printable_run)(p, n);
    const dv_t k20 = dv_set1(0x20), k5e = dv_set1(0x5e);
    DVK_SCAN(DVK_NONPRINT, dv_mor, 0);
}

DVK_LINK DV_TARGET size_t DVK(json_escape)(const uint8_t* p, size_t n)
{
    if (n < DV_W)
        return DVK_SHORT(json_escape)(p, n);
    const dv_t k20 = dv_set1(0x20), kq = dv_set1('"'), kbs = dv_set1('\\');
    DVK_SCAN(DVK_JSON, dv_mor, 0);
}

DVK_LINK DV_TARGET size_t DVK(html_escape)(const uint8_t* p, size_t n)
{
    if (n < DV_W)
        return DVK_SHORT(html_escape)(p, n);
    const dv_t k01 = dv_set1(1), k02 = dv_set1(2), kgt = dv_set1('>'), kap = dv_set1('\''), kq = dv_set1('"');
    DVK_SCAN(DVK_HTML, dv_mor, 0);
}

static DV_TARGET size_t dvk_find_not4(const uint8_t* p, size_t n, const uint8_t* set)
{
    const dv_t s0 = dv_set1(set[0]), s1 = dv_set1(set[1]), s2 = dv_set1(set[2]), s3 = dv_set1(set[3]);
    DVK_SCAN(DVK_IN4, dv_mand, DV_ALL);
}

DVK_LINK DV_TARGET size_t DVK(find_not)(const uint8_t* p, size_t n, const uint8_t* set, size_t setlen)
{
    uint8_t pad[4];
    if (n < DV_W || setlen == 0 || setlen > 4)
        return DVK_SHORT(find_not)(p, n, set, setlen);
    for (size_t k = 0; k < 4; k++)
        pad[k] = set[k < setlen ? k : 0];
    return dvk_find_not4(p, n, pad);
}

#define DVK_FOLD(v) dv_xor(v, dv_keep(dv_lt(dv_sub(v, first), span), bit))

#define DVK_CASE(FIRST)                                                          \
    const dv_t first = dv_set1(FIRST), span = dv_set1(26), bit = dv_set1(0x20);  \
    size_t i = 0;                                                                \
    for (; i + 4 * DV_W <= n; i += 4 * DV_W) {                                   \
        dv_t a0 = dv_load(src + i), a1 = dv_load(src + i + DV_W);                \
        dv_t a2 = dv_load(src + i + 2 * DV_W), a3 = dv_load(src + i + 3 * DV_W); \
        dv_store(dst + i, DVK_FOLD(a0));                                         \
        dv_store(dst + i + DV_W, DVK_FOLD(a1));                                  \
        dv_store(dst + i + 2 * DV_W, DVK_FOLD(a2));                              \
        dv_store(dst + i + 3 * DV_W, DVK_FOLD(a3));                              \
    }                                                                            \
    for (; i + DV_W <= n; i += DV_W) {                                           \
        dv_t a0 = dv_load(src + i);                                              \
        dv_store(dst + i, DVK_FOLD(a0));                                         \
    }                                                                            \
    if (i < n) {                                                                 \
        dv_t a0 = dv_load(src + n - DV_W);                                       \
        dv_store(dst + n - DV_W, DVK_FOLD(a0));                                  \
    }

DVK_LINK DV_TARGET void DVK(ascii_lower)(uint8_t* dst, const uint8_t* src, size_t n)
{
    if (n < DV_W) {
        DVK_SHORT(ascii_lower)(dst, src, n);
        return;
    }
    DVK_CASE('A')
}

DVK_LINK DV_TARGET void DVK(ascii_upper)(uint8_t* dst, const uint8_t* src, size_t n)
{
    if (n < DV_W) {
        DVK_SHORT(ascii_upper)(dst, src, n);
        return;
    }
    DVK_CASE('a')
}

static void dvk_install(simd_t* t)
{
    t->ascii_prefix = DVK(ascii_prefix);
    t->printable_run = DVK(printable_run);
    t->json_escape = DVK(json_escape);
    t->html_escape = DVK(html_escape);
    t->find_not = DVK(find_not);
    t->ascii_lower = DVK(ascii_lower);
    t->ascii_upper = DVK(ascii_upper);
}
