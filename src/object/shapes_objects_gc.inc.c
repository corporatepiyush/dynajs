static int init_shape_hash(JSRuntime* rt)
{
    rt->shape_hash_bits = 4;
    rt->shape_hash_size = 1 << rt->shape_hash_bits;
    rt->shape_hash_count = 0;
    if (dyn_os_entropy(&rt->shape_hash_seed, sizeof(rt->shape_hash_seed)) < 0)
        return -1;
    rt->shape_hash = js_mallocz_rt(rt, sizeof(rt->shape_hash[0]) * rt->shape_hash_size);
    if (!rt->shape_hash)
        return -1;
    return 0;
}

static uint32_t shape_hash(uint32_t h, uint32_t val)
{
    return (h + val) * 0x9e370001;
}

static uint32_t get_shape_hash(uint32_t h, int hash_bits)
{
    return h >> (32 - hash_bits);
}

static uint32_t shape_initial_hash(JSRuntime* rt, JSObject* proto)
{
    uint32_t h;
    h = shape_hash((uint32_t)rt->shape_hash_seed, (uintptr_t)proto);
    if (sizeof(proto) > 4)
        h = shape_hash(h, (uint64_t)(uintptr_t)proto >> 32);
    return h;
}

static int resize_shape_hash(JSRuntime* rt, int new_shape_hash_bits)
{
    int new_shape_hash_size, i;
    uint32_t h;
    JSShape **new_shape_hash, *sh, *sh_next;

    new_shape_hash_size = 1 << new_shape_hash_bits;
    new_shape_hash = js_mallocz_rt(rt, sizeof(rt->shape_hash[0]) * new_shape_hash_size);
    if (!new_shape_hash)
        return -1;
    for (i = 0; i < rt->shape_hash_size; i++) {
        for (sh = rt->shape_hash[i]; sh != NULL; sh = sh_next) {
            sh_next = sh->shape_hash_next;
            h = get_shape_hash(sh->hash, new_shape_hash_bits);
            sh->shape_hash_next = new_shape_hash[h];
            new_shape_hash[h] = sh;
        }
    }
    js_free_rt(rt, rt->shape_hash);
    rt->shape_hash_bits = new_shape_hash_bits;
    rt->shape_hash_size = new_shape_hash_size;
    rt->shape_hash = new_shape_hash;
    return 0;
}

static void js_shape_hash_link(JSRuntime* rt, JSShape* sh)
{
    uint32_t h;
    h = get_shape_hash(sh->hash, rt->shape_hash_bits);
    sh->shape_hash_next = rt->shape_hash[h];
    rt->shape_hash[h] = sh;
    rt->shape_hash_count++;
}

static void js_shape_hash_unlink(JSRuntime* rt, JSShape* sh)
{
    uint32_t h;
    JSShape** psh;

    h = get_shape_hash(sh->hash, rt->shape_hash_bits);
    psh = &rt->shape_hash[h];
    while (*psh != sh)
        psh = &(*psh)->shape_hash_next;
    *psh = sh->shape_hash_next;
    rt->shape_hash_count--;
}

static no_inline JSShape* js_new_shape2(JSContext* ctx, JSObject* proto,
    int hash_size, int prop_size)
{
    JSRuntime* rt = ctx->rt;
    JSShape* sh;

    if (2 * (rt->shape_hash_count + 1) > rt->shape_hash_size) {
        resize_shape_hash(rt, rt->shape_hash_bits + 1);
    }

    sh = js_new_shape_nohash(ctx, proto, hash_size, prop_size);
    if (!sh)
        return NULL;

    sh->hash = shape_initial_hash(ctx->rt, proto);
    sh->is_hashed = TRUE;
    js_shape_hash_link(ctx->rt, sh);
    return sh;
}

JSShape* js_new_shape2__ext(JSContext* ctx, JSObject* proto,
    int hash_size, int prop_size)
{
    return js_new_shape2(ctx, proto, hash_size, prop_size);
}

static JSShape* js_new_shape(JSContext* ctx, JSObject* proto)
{
    return js_new_shape2(ctx, proto, JS_PROP_INITIAL_HASH_SIZE,
        JS_PROP_INITIAL_SIZE);
}

static JSShape* js_clone_shape(JSContext* ctx, JSShape* sh1)
{
    JSShape* sh;
    size_t size;
    JSShapeProperty* pr;
    uint32_t i, hash_size;

    hash_size = sh1->prop_hash_mask + 1;
    size = get_shape_size(hash_size, sh1->prop_size);
    sh = js_malloc(ctx, size);
    if (!sh)
        return NULL;
    memcpy(&sh->header + 1, &sh1->header + 1,
        size - sizeof(JSGCObjectHeader));
    js_rc(sh)->ref_count = 1;
    add_gc_object(ctx->rt, &sh->header, JS_GC_OBJ_TYPE_SHAPE);
    sh->is_hashed = FALSE;
    sh->version = ++ctx->rt->shape_version;
    if (sh->proto) {
        JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, sh->proto));
    }
    for (i = 0, pr = get_shape_prop(sh); i < sh->prop_count; i++, pr++) {
        JS_DupAtom(ctx, pr->atom);
    }
    return sh;
}

static void js_free_shape0(JSRuntime* rt, JSShape* sh)
{
    uint32_t i;
    JSShapeProperty* pr;

    assert(js_rc(sh)->ref_count == 0);
    if (sh->is_hashed)
        js_shape_hash_unlink(rt, sh);
    if (sh->proto != NULL) {
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, sh->proto));
    }
    pr = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++) {
        JS_FreeAtomRT(rt, pr->atom);
        pr++;
    }
    remove_gc_object(&sh->header);
    js_free_rt(rt, sh);
}

void js_free_shape(JSRuntime* rt, JSShape* sh)
{
    if (unlikely(--js_rc(sh)->ref_count <= 0)) {
        js_free_shape0(rt, sh);
    }
}

static void js_free_shape_null(JSRuntime* rt, JSShape* sh)
{
    if (sh)
        js_free_shape(rt, sh);
}

static no_inline int resize_properties(JSContext* ctx, JSShape** psh,
    JSObject* p, uint32_t count)
{
    JSShape* sh;
    uint32_t new_size, new_hash_size, i;
    JSShapeProperty* pr;
    intptr_t h;
    JSShape* old_sh;

    sh = *psh;
    new_size = max_int(count, max_int(JS_PROP_INITIAL_SIZE, sh->prop_size * 3 / 2));
    if (p) {
        JSProperty* new_prop;
        new_prop = js_realloc(ctx, p->prop, sizeof(new_prop[0]) * new_size);
        if (unlikely(!new_prop))
            return -1;
        p->prop = new_prop;
    }
    new_hash_size = sh->prop_hash_mask + 1;
    while (new_hash_size < new_size)
        new_hash_size = 2 * new_hash_size;
    old_sh = sh;
    sh = js_malloc(ctx, get_shape_size(new_hash_size, new_size));
    if (!sh)
        return -1;
    remove_gc_object(&old_sh->header);

    js_rc(sh)->ref_count = 1;
    add_gc_object(ctx->rt, &sh->header, JS_GC_OBJ_TYPE_SHAPE);

    memcpy(&sh->header + 1, &old_sh->header + 1,
        sizeof(JSShape) - sizeof(JSGCObjectHeader));

    if (new_hash_size != (sh->prop_hash_mask + 1)) {
        js_shape_set_hash_size(sh, new_hash_size);
        memset(sh->hash_table, 0,
            sizeof(sh->hash_table[0]) * new_hash_size);
        memcpy(get_shape_prop(sh), get_shape_prop(old_sh),
            sizeof(JSShapeProperty) * old_sh->prop_count);
        for (i = 0, pr = get_shape_prop(sh); i < sh->prop_count; i++, pr++) {
            if (pr->atom != JS_ATOM_NULL) {
                h = prop_hash_bucket(pr->atom, sh->prop_hash_mask);
                pr->hash_next = sh->hash_table[h];
                sh->hash_table[h] = i + 1;
            }
        }
    } else {
        memcpy(sh->hash_table, old_sh->hash_table,
            sizeof(sh->hash_table[0]) * new_hash_size);

        memcpy(get_shape_prop(sh), get_shape_prop(old_sh),
            sizeof(JSShapeProperty) * old_sh->prop_count);
    }
    js_free(ctx, old_sh);
    *psh = sh;
    sh->prop_size = new_size;
    return 0;
}

int compact_properties(JSContext* ctx, JSObject* p)
{
    JSShape *sh, *old_sh;
    intptr_t h;
    uint32_t new_hash_size, i, j, new_size;
    JSShapeProperty *old_pr, *pr;
    JSProperty *prop, *new_prop;

    sh = p->shape;
    assert(!sh->is_hashed);

    new_size = max_int(JS_PROP_INITIAL_SIZE,
        sh->prop_count - sh->deleted_prop_count);
    assert(new_size <= sh->prop_size);

    new_hash_size = sh->prop_hash_mask + 1;
    while ((new_hash_size / 2) >= new_size)
        new_hash_size = new_hash_size / 2;

    old_sh = sh;
    sh = js_malloc(ctx, get_shape_size(new_hash_size, new_size));
    if (!sh)
        return -1;
    remove_gc_object(&old_sh->header);

    js_rc(sh)->ref_count = 1;
    add_gc_object(ctx->rt, &sh->header, JS_GC_OBJ_TYPE_SHAPE);

    memcpy(&sh->header + 1, &old_sh->header + 1,
        sizeof(JSShape) - sizeof(JSGCObjectHeader));

    memset(sh->hash_table, 0, sizeof(sh->hash_table[0]) * new_hash_size);
    js_shape_set_hash_size(sh, new_hash_size);

    j = 0;
    old_pr = get_shape_prop(old_sh);
    pr = get_shape_prop(sh);
    prop = p->prop;
    for (i = 0; i < sh->prop_count; i++) {
        if (old_pr->atom != JS_ATOM_NULL) {
            pr->atom = old_pr->atom;
            pr->flags = old_pr->flags;
            h = prop_hash_bucket(old_pr->atom, sh->prop_hash_mask);
            pr->hash_next = sh->hash_table[h];
            sh->hash_table[h] = j + 1;
            prop[j] = prop[i];
            j++;
            pr++;
        }
        old_pr++;
    }
    assert(j == (sh->prop_count - sh->deleted_prop_count));
    sh->prop_size = new_size;
    sh->deleted_prop_count = 0;
    sh->prop_count = j;

    p->shape = sh;
    js_free(ctx, old_sh);

    new_prop = js_realloc_rt(ctx->rt, p->prop, sizeof(new_prop[0]) * new_size);
    if (new_prop)
        p->prop = new_prop;
    return 0;
}

static int add_shape_property(JSContext* ctx, JSShape** psh,
    JSObject* p, JSAtom atom, int prop_flags)
{
    JSRuntime* rt = ctx->rt;
    JSShape* sh = *psh;
    JSShapeProperty *pr, *prop;
    uint32_t new_shape_hash = 0;
    intptr_t h;

    if (sh->is_hashed) {
        js_shape_hash_unlink(rt, sh);
        new_shape_hash = shape_hash(shape_hash(sh->hash, atom), prop_flags);
    }

    if (unlikely(sh->prop_count >= sh->prop_size)) {
        if (resize_properties(ctx, psh, p, sh->prop_count + 1)) {
            if (sh->is_hashed)
                js_shape_hash_link(rt, sh);
            return -1;
        }
        sh = *psh;
    }
    if (sh->is_hashed) {
        sh->hash = new_shape_hash;
        js_shape_hash_link(rt, sh);
    }
    sh->version = ++rt->shape_version;
    prop = get_shape_prop(sh);
    pr = &prop[sh->prop_count++];
    pr->atom = JS_DupAtom(ctx, atom);
    pr->flags = prop_flags;
#if CONFIG_FAST_PROP_TEARDOWN
    if (prop_flags & JS_PROP_TMASK)
        sh->all_plain = FALSE;
#endif
    h = prop_hash_bucket(atom, sh->prop_hash_mask);
    pr->hash_next = sh->hash_table[h];
    sh->hash_table[h] = sh->prop_count;
    return 0;
}

int add_shape_property__ext(JSContext* ctx, JSShape** psh,
    JSObject* p, JSAtom atom, int prop_flags)
{
    return add_shape_property(ctx, psh, p, atom, prop_flags);
}

static JSShape* find_hashed_shape_proto(JSRuntime* rt, JSObject* proto, int bare)
{
    JSShape* sh1;
    uint32_t h, h1;

    h = shape_initial_hash(rt, proto);
    h1 = get_shape_hash(h, rt->shape_hash_bits);
    for (sh1 = rt->shape_hash[h1]; sh1 != NULL; sh1 = sh1->shape_hash_next) {
        if (sh1->hash == h && sh1->proto == proto && sh1->prop_count == 0 && (sh1->prop_size == 0) == bare) {
            return sh1;
        }
    }
    return NULL;
}

static JSShape* find_hashed_shape_prop(JSRuntime* rt, JSShape* sh,
    JSAtom atom, int prop_flags)
{
    JSShape* sh1;
    uint32_t h, h1, i, n;

    h = sh->hash;
    h = shape_hash(h, atom);
    h = shape_hash(h, prop_flags);
    h1 = get_shape_hash(h, rt->shape_hash_bits);
    for (sh1 = rt->shape_hash[h1]; sh1 != NULL; sh1 = sh1->shape_hash_next) {
        if (sh1->hash == h && sh1->proto == sh->proto && sh1->prop_count == ((n = sh->prop_count) + 1)) {
            JSShapeProperty* prop = get_shape_prop(sh);
            JSShapeProperty* prop1 = get_shape_prop(sh1);
            if (unlikely(prop1[n].atom != atom) || unlikely(prop1[n].flags != prop_flags))
                goto next;
            for (i = 0; i < n; i++) {
                if (unlikely(prop1[i].atom != prop[i].atom) || unlikely(prop1[i].flags != prop[i].flags))
                    goto next;
            }
            return sh1;
        }
    next:;
    }
    return NULL;
}

static __maybe_unused void JS_DumpShape(JSRuntime* rt, int i, JSShape* sh)
{
    char atom_buf[ATOM_GET_STR_BUF_SIZE];
    int j;

    printf("%5d %3d%c %14p %5d %5d", i,
        js_rc(sh)->ref_count, " *"[sh->is_hashed],
        (void*)sh->proto, sh->prop_size, sh->prop_count);
    for (j = 0; j < sh->prop_count; j++) {
        printf(" %s", JS_AtomGetStrRT(rt, atom_buf, sizeof(atom_buf), get_shape_prop(sh)[j].atom));
    }
    printf("\n");
}

static __maybe_unused void JS_DumpShapes(JSRuntime* rt)
{
    int i;
    JSShape* sh;
    struct list_head* el;
    JSObject* p;
    JSGCObjectHeader* gp;

    printf("JSShapes: {\n");
    printf("%5s %4s %14s %5s %5s %s\n", "SLOT", "REFS", "PROTO", "SIZE", "COUNT", "PROPS");
    for (i = 0; i < rt->shape_hash_size; i++) {
        for (sh = rt->shape_hash[i]; sh != NULL; sh = sh->shape_hash_next) {
            JS_DumpShape(rt, i, sh);
            assert(sh->is_hashed);
        }
    }
    list_for_each(el, &rt->gc_obj_list)
    {
        gp = list_entry(el, JSGCObjectHeader, link);
        if (js_rc(gp)->gc_obj_type == JS_GC_OBJ_TYPE_JS_OBJECT) {
            p = (JSObject*)gp;
            if (!p->shape->is_hashed) {
                JS_DumpShape(rt, -1, p->shape);
            }
        }
    }
    printf("}\n");
}

static no_inline JSValue JS_NewObjectFromShape_slow(JSContext* ctx, JSShape* sh, JSClassID class_id,
    JSProperty* props)
{
    JSObject* p;
    int i;

    if (unlikely(class_id >= JS_CLASS_INIT_COUNT && !JS_IsRegisteredClass(ctx->rt, class_id))) {
        JS_ThrowInternalError(ctx, "class %u is not registered", class_id);
        goto fail;
    }
    js_trigger_gc(ctx->rt, sizeof(JSObject));
#ifdef CONFIG_OBJ_POOL
    p = js_obj_pool_alloc(ctx);
#elif defined(CONFIG_NURSERY_PROBE)
    p = js_nursery_probe_alloc_rt(ctx->rt, sizeof(JSObject));
    if (unlikely(!p))
        p = js_malloc(ctx, sizeof(JSObject));
#else
    p = js_malloc_rt_fast(ctx->rt, sizeof(JSObject));
    if (unlikely(!p))
        JS_ThrowOutOfMemory(ctx);
#endif
    if (unlikely(!p))
        goto fail;
    p->class_id = class_id;
    p->is_std_array_prototype = 0;
    p->extensible = TRUE;
    p->free_mark = 0;
    p->is_exotic = 0;
    p->fast_array = 0;
    p->is_constructor = 0;
    p->has_immutable_prototype = 0;
    p->tmp_mark = 0;
    p->is_HTMLDDA = 0;
    p->legacy_regexp = 0;
    p->ta_immutable = 0;
    p->weakref_count = 0;
    p->u.opaque = NULL;
    p->shape = sh;
#ifdef CONFIG_NURSERY_PROBE
    p->prop = js_nursery_probe_alloc_rt(ctx->rt, sizeof(JSProperty) * sh->prop_size);
    if (unlikely(!p->prop))
        p->prop = js_malloc(ctx, sizeof(JSProperty) * sh->prop_size);
#else
    p->prop = js_malloc_rt_fast(ctx->rt, sizeof(JSProperty) * sh->prop_size);
    if (unlikely(!p->prop))
        JS_ThrowOutOfMemory(ctx);
#endif
    if (unlikely(!p->prop)) {
#ifdef CONFIG_OBJ_POOL
        js_obj_pool_free(ctx->rt, p);
#else
        js_free(ctx, p);
#endif
    fail:
        if (props) {
            JSShapeProperty* prs = get_shape_prop(sh);
            for (i = 0; i < sh->prop_count; i++) {
                free_property(ctx->rt, &props[i], prs->flags);
                prs++;
            }
        }
        js_free_shape(ctx->rt, sh);
        return JS_EXCEPTION;
    }

    switch (class_id) {
    case JS_CLASS_OBJECT:
        break;
    case JS_CLASS_ARRAY: {
        JSProperty* pr;
        p->is_exotic = 1;
        p->fast_array = 1;
        p->u.array.u.values = NULL;
        p->u.array.count = 0;
        p->u.array.u1.size = 0;
        p->u.array.head = 0;
        if (!props) {
            if (likely(sh == ctx->array_shape)) {
                pr = &p->prop[0];
            } else {
                pr = add_property(ctx, p, JS_ATOM_length,
                    JS_PROP_WRITABLE | JS_PROP_LENGTH);
                if (unlikely(!pr)) {
                    // add_property may have replaced p->shape and released sh: p->shape holds the reference now
                    sh = p->shape;
                    js_free(ctx, p->prop);
#ifdef CONFIG_OBJ_POOL
                    js_obj_pool_free(ctx->rt, p);
#else
                    js_free(ctx, p);
#endif
                    js_free_shape(ctx->rt, sh);
                    return JS_EXCEPTION;
                }
            }
            pr->u.value = JS_NewInt32(ctx, 0);
        }
    } break;
    case JS_CLASS_C_FUNCTION:
        p->prop[0].u.value = JS_UNDEFINED;
        break;
    case JS_CLASS_ARGUMENTS:
    case JS_CLASS_MAPPED_ARGUMENTS:
    case JS_CLASS_UINT8C_ARRAY:
    case JS_CLASS_INT8_ARRAY:
    case JS_CLASS_UINT8_ARRAY:
    case JS_CLASS_INT16_ARRAY:
    case JS_CLASS_UINT16_ARRAY:
    case JS_CLASS_INT32_ARRAY:
    case JS_CLASS_UINT32_ARRAY:
    case JS_CLASS_BIG_INT64_ARRAY:
    case JS_CLASS_BIG_UINT64_ARRAY:
    case JS_CLASS_FLOAT16_ARRAY:
    case JS_CLASS_FLOAT32_ARRAY:
    case JS_CLASS_FLOAT64_ARRAY:
        p->is_exotic = 1;
        p->fast_array = 1;
        p->u.array.u.ptr = NULL;
        p->u.array.count = 0;
        p->u.array.head = 0;
        break;
    case JS_CLASS_DATAVIEW:
        p->u.array.u.ptr = NULL;
        p->u.array.count = 0;
        break;
    case JS_CLASS_NUMBER:
    case JS_CLASS_STRING:
    case JS_CLASS_BOOLEAN:
    case JS_CLASS_SYMBOL:
    case JS_CLASS_BIG_INT:
        p->u.object_data = JS_UNDEFINED;
        goto set_exotic;
    case JS_CLASS_DATE:
        p->u.object_data = JS_UNDEFINED;
        p->u.date.fields_cache = NULL;
        goto set_exotic;
    case JS_CLASS_REGEXP:
        p->u.regexp.pattern = NULL;
        p->u.regexp.bytecode = NULL;
        break;
    case JS_CLASS_GLOBAL_OBJECT:
        p->u.global_object.uninitialized_vars = JS_UNDEFINED;
        break;
    default:
    set_exotic:
        if (ctx->rt->class_array[class_id].exotic) {
            p->is_exotic = 1;
        }
        break;
    }
    js_rc(p)->ref_count = 1;
    add_gc_object(ctx->rt, &p->header, JS_GC_OBJ_TYPE_JS_OBJECT);
    if (props) {
        for (i = 0; i < sh->prop_count; i++)
            p->prop[i] = props[i];
    }
    return JS_MKPTR(JS_TAG_OBJECT, p);
}

static JSValue JS_NewObjectFromShape(JSContext* ctx, JSShape* sh, JSClassID class_id,
    JSProperty* props)
{
#if !defined(CONFIG_OBJ_POOL) && !defined(CONFIG_NURSERY_PROBE) && !defined(__SANITIZE_ADDRESS__) && !defined(FORCE_GC_AT_MALLOC)
    JSRuntime* rt = ctx->rt;
    if (likely((class_id == JS_CLASS_OBJECT
                || class_id == JS_CLASS_BYTECODE_FUNCTION
                || (class_id == JS_CLASS_ARRAY
                    && (sh == ctx->array_shape || sh == ctx->regexp_result_shape)))
            && (rt->malloc_ctx.malloc_state.malloc_size + sizeof(JSObject)) <= rt->malloc_gc_threshold)) {
        int obj_idx;
        JSObject* p = js_malloc_rt_quick(rt, sizeof(JSObject), &obj_idx);
        if (likely(p != NULL)) {
            JSProperty* prop = js_malloc_rt_quick(rt, sizeof(JSProperty) * (size_t)sh->prop_size, NULL);
            if (likely(prop != NULL)) {
                p->class_id = (uint16_t)class_id;
                p->is_std_array_prototype = 0;
                p->extensible = TRUE;
                p->free_mark = 0;
                p->is_exotic = 0;
                p->fast_array = 0;
                p->is_constructor = 0;
                p->has_immutable_prototype = 0;
                p->tmp_mark = 0;
                p->is_HTMLDDA = 0;
                p->legacy_regexp = 0;
                p->ta_immutable = 0;
                p->weakref_count = 0;
                p->u.opaque = NULL;
                p->shape = sh;
                p->prop = prop;
                if (class_id == JS_CLASS_BYTECODE_FUNCTION) {
                    p->u.func.function_bytecode = NULL;
                    p->u.func.home_object = NULL;
                    p->u.func.var_refs = NULL;
                } else if (class_id == JS_CLASS_ARRAY) {
                    p->is_exotic = 1;
                    p->fast_array = 1;
                    p->u.array.u.values = NULL;
                    p->u.array.count = 0;
                    p->u.array.u1.size = 0;
                    p->u.array.head = 0;
                    if (!props)
                        prop[0].u.value = JS_NewInt32(ctx, 0);
                }
                if (props) {
                    int i, n = sh->prop_count;
                    for (i = 0; i < n; i++)
                        prop[i] = props[i];
                }
                js_rc(p)->ref_count = 1;
                add_gc_object(rt, &p->header, JS_GC_OBJ_TYPE_JS_OBJECT);
                return JS_MKPTR(JS_TAG_OBJECT, p);
            }
            js_free_rt_quick(rt, p, obj_idx);
        }
    }
#endif
    return JS_NewObjectFromShape_slow(ctx, sh, class_id, props);
}

JSValue JS_NewObjectFromShape__ext(JSContext* ctx, JSShape* sh, JSClassID class_id,
    JSProperty* props)
{
    return JS_NewObjectFromShape(ctx, sh, class_id, props);
}

JSValue JS_NewObjectFromProps(JSContext* ctx, JSShapeCache* t, int n,
    JSAtom* atoms, JSValue* vals)
{
    JSShape* sh = t ? (JSShape*)t->shape : NULL;
    JSValue obj;
    JSObject* p;
    int i, ret = 0;

    if (sh && sh->prop_count == n && sh->proto == get_proto_obj(ctx->class_proto[JS_CLASS_OBJECT])) {
        JSShapeProperty* prs = get_shape_prop(sh);
        for (i = 0; i < n && prs[i].atom == atoms[i]; i++)
            ;
        if (i == n) {
            obj = JS_NewObjectFromShape(ctx, js_dup_shape(sh), JS_CLASS_OBJECT, NULL);
            if (JS_IsException(obj))
                goto fail;
            p = JS_VALUE_GET_OBJ(obj);
            for (i = 0; i < n; i++) {
                p->prop[i].u.value = vals[i];
                JS_FreeAtom(ctx, atoms[i]);
            }
            return obj;
        }
    }
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        goto fail;
    for (i = 0; i < n; i++) {
        if (ret == 0 && JS_DefinePropertyValue(ctx, obj, atoms[i], vals[i], JS_PROP_C_W_E) < 0)
            ret = -1;
        else if (ret != 0)
            JS_FreeValue(ctx, vals[i]);
        JS_FreeAtom(ctx, atoms[i]);
    }
    if (ret < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (t) {
        JSShape* nsh = JS_VALUE_GET_OBJ(obj)->shape;
        if (nsh->is_hashed && nsh != sh) {
            if (sh)
                js_free_shape(ctx->rt, sh);
            t->shape = js_dup_shape(nsh);
        }
    }
    return obj;
fail:
    for (i = 0; i < n; i++) {
        JS_FreeValue(ctx, vals[i]);
        JS_FreeAtom(ctx, atoms[i]);
    }
    return JS_EXCEPTION;
}

void JS_MarkShapeCache(JSRuntime* rt, const JSShapeCache* t, JS_MarkFunc* mark_func)
{
    if (t->shape)
        mark_func(rt, &((JSShape*)t->shape)->header);
}

void JS_FreeShapeCache(JSRuntime* rt, JSShapeCache* t)
{
    if (t && t->shape) {
        js_free_shape(rt, (JSShape*)t->shape);
        t->shape = NULL;
    }
}

static int js_prop_cache_probe(JSContext* ctx, JSValueConst obj, JSAtom atom,
    JSPropCache* pc, JSValue* pval)
{
    JSObject* p;
    JSShape* sh;
    JSShapeProperty* prs;
    JSProperty* pr;

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return -1;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_OBJECT)
        return -1;
    sh = p->shape;
    if (pc->shape == sh) {
        *pval = JS_DupValue(ctx, p->prop[pc->idx].u.value);
        return 1;
    }
    prs = find_own_property(&pr, p, atom);
    if (!prs || (prs->flags & JS_PROP_TMASK))
        return -1;
    if (sh->is_hashed) {
        if (pc->shape)
            js_free_shape(ctx->rt, (JSShape*)pc->shape);
        pc->shape = js_dup_shape(sh);
        pc->idx = (uint32_t)(prs - get_shape_prop(sh));
    }
    *pval = JS_DupValue(ctx, pr->u.value);
    return 1;
}

int JS_GetOwnDataCached(JSContext* ctx, JSValueConst obj, JSAtom atom, JSPropCache* pc, JSValue* pval)
{
    JSPropertyDescriptor desc;
    int r;

    if (js_prop_cache_probe(ctx, obj, atom, pc, pval) == 1)
        return 1;
    *pval = JS_UNDEFINED;
    r = JS_GetOwnProperty(ctx, &desc, obj, atom);
    if (r <= 0)
        return r;
    JS_FreeValue(ctx, desc.getter);
    JS_FreeValue(ctx, desc.setter);
    *pval = desc.value;
    return 1;
}

JSValue JS_GetPropertyCached(JSContext* ctx, JSValueConst obj, JSAtom atom, JSPropCache* pc)
{
    JSValue v;
    if (js_prop_cache_probe(ctx, obj, atom, pc, &v) == 1)
        return v;
    return JS_GetProperty(ctx, obj, atom);
}

JS_BOOL JS_SameShape(JSValueConst a, JSValueConst b)
{
    JSObject *pa, *pb;
    if (JS_VALUE_GET_TAG(a) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(b) != JS_TAG_OBJECT)
        return FALSE;
    pa = JS_VALUE_GET_OBJ(a);
    pb = JS_VALUE_GET_OBJ(b);
    return pa->class_id == JS_CLASS_OBJECT && pb->class_id == JS_CLASS_OBJECT
        && pa->shape == pb->shape;
}

void JS_FreePropCache(JSRuntime* rt, JSPropCache* pc)
{
    if (pc && pc->shape) {
        js_free_shape(rt, (JSShape*)pc->shape);
        pc->shape = NULL;
    }
}

JSValue JS_NewObjectProtoClass(JSContext* ctx, JSValueConst proto_val,
    JSClassID class_id)
{
    JSShape* sh;
    JSObject* proto;

    proto = get_proto_obj(proto_val);
    sh = find_hashed_shape_proto(ctx->rt, proto, 0);
    if (likely(sh)) {
        sh = js_dup_shape(sh);
    } else {
        sh = js_new_shape(ctx, proto);
        if (!sh)
            return JS_EXCEPTION;
    }
    return JS_NewObjectFromShape(ctx, sh, class_id, NULL);
}

JSValue JS_NewObjectProtoClassBare(JSContext* ctx, JSValueConst proto_val,
    JSClassID class_id)
{
    JSShape* sh;
    JSObject* proto;

    proto = get_proto_obj(proto_val);
    sh = find_hashed_shape_proto(ctx->rt, proto, 1);
    if (likely(sh)) {
        sh = js_dup_shape(sh);
    } else {
        sh = js_new_shape2(ctx, proto, JS_PROP_INITIAL_HASH_SIZE, 0);
        if (!sh)
            return JS_EXCEPTION;
    }
    return JS_NewObjectFromShape(ctx, sh, class_id, NULL);
}

JSValue JS_NewObjectProtoClassAlloc(JSContext* ctx, JSValueConst proto_val,
    JSClassID class_id, int n_alloc_props)
{
    JSShape* sh;
    JSObject* proto;
    int hash_size, hash_bits;

    if (n_alloc_props <= JS_PROP_INITIAL_SIZE) {
        n_alloc_props = JS_PROP_INITIAL_SIZE;
        hash_size = JS_PROP_INITIAL_HASH_SIZE;
    } else {
        hash_bits = 32 - clz32(n_alloc_props - 1);
        hash_size = 1 << hash_bits;
    }
    proto = get_proto_obj(proto_val);
    sh = js_new_shape_nohash(ctx, proto, hash_size, n_alloc_props);
    if (!sh)
        return JS_EXCEPTION;
    return JS_NewObjectFromShape(ctx, sh, class_id, NULL);
}

#if CONFIG_PRESIZE_CTOR
force_inline JSShapeProperty* find_own_property(JSProperty** ppr,
    JSObject* p,
    JSAtom atom);

static void js_ctor_presize_chain_free(JSRuntime* rt, JSCtorPresize* cp)
{
    int i;

    for (i = 0; i < cp->chain_n; i++)
        js_free_shape(rt, cp->chain[i]);
    cp->chain_n = 0;
}

static BOOL js_ctor_presize_proto_safe(JSObject* proto, JSCtorPresize* cp)
{
    int i;

    for (i = 0; i < cp->field_count; i++) {
        JSObject* p1 = proto;
        JSAtom atom = cp->fields[i];
        while (p1) {
            JSShapeProperty* prs;
            JSProperty* pr;
            if (p1->is_exotic)
                return FALSE;
            prs = find_own_property(&pr, p1, atom);
            if (prs) {
                if ((prs->flags & JS_PROP_TMASK) || !(prs->flags & JS_PROP_WRITABLE))
                    return FALSE;
                break;
            }
            p1 = p1->shape->proto;
        }
    }
    return TRUE;
}

static JSShape* js_ctor_presize_build_shape(JSContext* ctx, JSCtorPresize* cp,
    JSValueConst proto_val)
{
    JSObject* proto = get_proto_obj(proto_val);
    JSValue tmp;
    JSObject* tp;
    int i;

    if (cp->cached_shape && cp->cached_shape->proto == proto)
        return cp->cached_shape;

    tmp = JS_NewObjectProtoClass(ctx, proto_val, JS_CLASS_OBJECT);
    if (JS_IsException(tmp))
        return NULL;
    tp = JS_VALUE_GET_OBJ(tmp);
    for (i = 0; i < cp->field_count; i++) {
        JSProperty* pr = add_property(ctx, tp, cp->fields[i], JS_PROP_C_W_E);
        if (!pr) {
            JS_FreeValue(ctx, tmp);
            return NULL;
        }
        pr->u.value = JS_UNDEFINED;
    }
    if (cp->cached_shape)
        js_free_shape(ctx->rt, cp->cached_shape);
    cp->cached_shape = js_dup_shape(tp->shape);
    JS_FreeValue(ctx, tmp);
    js_ctor_presize_chain_free(ctx->rt, cp);
    cp->learned = 0;
    return cp->cached_shape;
}

static no_inline void js_ctor_presize_learn(JSContext* ctx, JSCtorPresize* cp, JSObject* p)
{
    JSShape* sh = p->shape;
    JSShapeProperty* prs;
    JSValue tmp;
    JSObject* tp;
    int i, n;

    cp->learned = 1;
    if (!cp->cached_shape || p->class_id != JS_CLASS_OBJECT || p->is_exotic || p->fast_array)
        return;
    if (!sh->is_hashed || sh->proto != cp->cached_shape->proto || sh->deleted_prop_count != 0)
        return;
    n = (int)sh->prop_count - cp->field_count;
    if (n <= 0 || n > JS_CTOR_CHAIN_MAX)
        return;
    prs = get_shape_prop(sh);
    for (i = 0; i < (int)sh->prop_count; i++) {
        if (prs[i].flags != JS_PROP_C_W_E || (i < cp->field_count && prs[i].atom != cp->fields[i]))
            return;
    }
    tmp = JS_NewObjectFromShape(ctx, js_dup_shape(cp->cached_shape), JS_CLASS_OBJECT, NULL);
    if (JS_IsException(tmp)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    tp = JS_VALUE_GET_OBJ(tmp);
    for (i = 0; i < cp->field_count; i++)
        tp->prop[i].u.value = JS_UNDEFINED;
    for (i = 0; i < n; i++) {
        JSProperty* pr = add_property(ctx, tp, prs[cp->field_count + i].atom, JS_PROP_C_W_E);
        if (!pr) {
            js_drop_catchable_exception(ctx);
            break;
        }
        pr->u.value = JS_UNDEFINED;
        if (!tp->shape->is_hashed)
            break;
        cp->chain[cp->chain_n++] = js_dup_shape(tp->shape);
    }
    JS_FreeValue(ctx, tmp);
}

static BOOL js_ctor_presize_chain_cached(JSObject* proto, JSCtorPresize* cp)
{
    int i;
    if (cp->safe_depth == 0)
        return FALSE;
    for (i = 0; i < cp->safe_depth; i++) {
        if (!proto || proto->shape->version != cp->safe_version[i] || proto->is_exotic)
            return FALSE;
        proto = proto->shape->proto;
    }
    return proto == NULL;
}

static void js_ctor_presize_remember_chain(JSObject* proto, JSCtorPresize* cp)
{
    JSObject* p1;
    int n = 0;

    cp->safe_depth = 0;
    for (p1 = proto; p1; p1 = p1->shape->proto) {
        if (n == JS_CTOR_SAFE_CHAIN_MAX)
            return;
        n++;
    }
    for (p1 = proto; p1; p1 = p1->shape->proto)
        cp->safe_version[cp->safe_depth++] = p1->shape->version;
}

static JSValue js_ctor_presize_new_this(JSContext* ctx, JSCtorPresize* cp,
    JSValue proto_val)
{
    JSShape* sh;
    JSValue obj;
    JSObject* p;
    JSObject* proto = get_proto_obj(proto_val);
    int i;

    if (js_ctor_presize_chain_cached(proto, cp)) {
        sh = js_ctor_presize_build_shape(ctx, cp, proto_val);
    } else if (!js_ctor_presize_proto_safe(proto, cp)) {
        cp->safe_depth = 0;
        sh = NULL;
    } else {
        js_ctor_presize_remember_chain(proto, cp);
        sh = js_ctor_presize_build_shape(ctx, cp, proto_val);
    }

    if (!sh) {
        obj = JS_NewObjectProtoClass(ctx, proto_val, JS_CLASS_OBJECT);
        JS_FreeValue(ctx, proto_val);
        return obj;
    }
    obj = JS_NewObjectFromShape(ctx, js_dup_shape(sh), JS_CLASS_OBJECT, NULL);
    JS_FreeValue(ctx, proto_val);
    if (JS_IsException(obj))
        return obj;
    p = JS_VALUE_GET_OBJ(obj);
    for (i = 0; i < cp->field_count; i++)
        p->prop[i].u.value = JS_UNDEFINED;
    return obj;
}
#endif

#if CONFIG_PRESIZE_LITERAL
static JSValue js_object_presize_new(JSContext* ctx, JSObjectPresizeSite* st)
{
    JSObject* proto = get_proto_obj(ctx->class_proto[JS_CLASS_OBJECT]);
    JSValue obj;
    JSObject* p;
    int i;

    if (!st->cached_shape || st->cached_shape->proto != proto) {
        JSValue tmp = JS_NewObject(ctx);
        JSObject* tp;

        if (JS_IsException(tmp))
            return tmp;
        tp = JS_VALUE_GET_OBJ(tmp);
        for (i = 0; i < st->field_count; i++) {
            JSProperty* pr = add_property(ctx, tp, st->fields[i], JS_PROP_C_W_E);
            if (!pr) {
                JS_FreeValue(ctx, tmp);
                js_drop_catchable_exception(ctx);
                return JS_NewObject(ctx);
            }
            pr->u.value = JS_UNDEFINED;
        }
        if (st->cached_shape)
            js_free_shape(ctx->rt, st->cached_shape);
        st->cached_shape = js_dup_shape(tp->shape);
        JS_FreeValue(ctx, tmp);
    }

    obj = JS_NewObjectFromShape(ctx, js_dup_shape(st->cached_shape),
        JS_CLASS_OBJECT, NULL);
    if (JS_IsException(obj))
        return obj;
    p = JS_VALUE_GET_OBJ(obj);
    for (i = 0; i < st->field_count; i++)
        p->prop[i].u.value = JS_UNDEFINED;
    return obj;
}

#if CONFIG_LITERAL_BOILERPLATE
static JSShape* js_object_presize_site_shape(JSContext* ctx, JSObject* p,
    int nf)
{
    JSShape* sh;
    JSShapeProperty* pr;
    int i;

    if (nf < 2 || nf > JS_PRESIZE_MAX_FIELDS)
        return NULL;
    if (p->class_id != JS_CLASS_OBJECT || p->is_exotic || p->fast_array)
        return NULL;
    sh = p->shape;
    if (sh->proto != get_proto_obj(ctx->class_proto[JS_CLASS_OBJECT]))
        return NULL;
    if (sh->prop_count != nf || sh->deleted_prop_count != 0)
        return NULL;
    pr = get_shape_prop(sh);
    for (i = 0; i < nf; i++) {
        if (pr->flags != JS_PROP_C_W_E || __JS_AtomIsTaggedInt(pr->atom))
            return NULL;
        pr++;
    }
    return sh;
}

static JSObjectPresizeSite* js_object_presize_site_fill(
    JSContext* ctx, JSObjectPresizeSite* st, uint32_t bc_offset,
    JSShape* sh, int nf)
{
    JSAtom* fields;
    int i;

    fields = js_malloc_rt(ctx->rt, sizeof(JSAtom) * nf);
    if (!fields)
        return NULL;
    for (i = 0; i < nf; i++)
        fields[i] = JS_DupAtom(ctx, get_shape_prop(sh)[i].atom);
    if (st->fields) {
        for (i = 0; i < st->field_count; i++)
            JS_FreeAtom(ctx, st->fields[i]);
        js_free(ctx, st->fields);
    }
    if (st->cached_shape)
        js_free_shape(ctx->rt, st->cached_shape);
    st->fields = fields;
    st->field_count = nf;
    st->cached_shape = js_dup_shape(sh);
    return st;
}

static inline BOOL js_object_presize_define_fast(JSContext* ctx, JSObject* po,
    JSObjectPresizeSite* st, int nf, JSAtom atom, JSValue v)
{
    JSShapeProperty* pr;

    if (!st || po->shape != st->cached_shape || nf >= po->shape->prop_count)
        return FALSE;
    pr = get_shape_prop(po->shape) + nf;
    if (pr->atom != atom || pr->flags != JS_PROP_C_W_E)
        return FALSE;
    JS_FreeValue(ctx, po->prop[nf].u.value);
    po->prop[nf].u.value = v;
    return TRUE;
}

static JSObjectPresizeSite* js_object_presize_record_site(
    JSContext* ctx, JSFunctionBytecode* b, JSObjectPresizeSite* st,
    uint32_t bc_offset, JSObject* p, int nf)
{
    JSObjectPresize* ps;
    JSShape* sh;

    if (st != NULL && st->cached_shape == p->shape)
        return st;

    sh = js_object_presize_site_shape(ctx, p, nf);
    if (!sh)
        return NULL;

    if (st != NULL) {
        return js_object_presize_site_fill(ctx, st, bc_offset, sh, nf);
    }

    ps = b->obj_presize;
    if (ps != NULL) {
        int si;
        for (si = 0; si < ps->site_count; si++)
            if (ps->sites[si].bc_offset == bc_offset)
                return &ps->sites[si];
        if (ps->site_count >= ps->site_cap || ps->site_count >= JS_PRESIZE_MAX_SITES)
            return NULL;
    } else {
        ps = js_mallocz_rt(ctx->rt, sizeof(*ps) + sizeof(JSObjectPresizeSite) * 4);
        if (!ps)
            return NULL;
        ps->site_count = 0;
        ps->site_cap = 4;
        b->obj_presize = ps;
    }
    st = &ps->sites[ps->site_count];
    memset(st, 0, sizeof(*st));
    st->bc_offset = bc_offset;
    st = js_object_presize_site_fill(ctx, st, bc_offset, sh, nf);
    if (st)
        ps->site_count++;
    return st;
}
#endif
#endif

int JS_SetObjectData(JSContext* ctx, JSValueConst obj, JSValue val)
{
    JSObject* p;

    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        p = JS_VALUE_GET_OBJ(obj);
        switch (p->class_id) {
        case JS_CLASS_NUMBER:
        case JS_CLASS_STRING:
        case JS_CLASS_BOOLEAN:
        case JS_CLASS_SYMBOL:
        case JS_CLASS_BIG_INT:
            JS_FreeValue(ctx, p->u.object_data);
            p->u.object_data = val;
            return 0;
        case JS_CLASS_DATE:
            JS_FreeValue(ctx, p->u.object_data);
            p->u.object_data = val;
            if (unlikely(p->u.date.fields_cache != NULL)) {
                p->u.date.fields_cache->e[0].valid = 0;
                p->u.date.fields_cache->e[1].valid = 0;
            }
            return 0;
        }
    }
    JS_FreeValue(ctx, val);
    if (!JS_IsException(obj))
        JS_ThrowTypeError(ctx, "invalid object type");
    return -1;
}

JSValue JS_NewObjectClass(JSContext* ctx, int class_id)
{
    JSValueConst proto = (uint32_t)class_id < (uint32_t)ctx->rt->class_count ? ctx->class_proto[class_id] : JS_NULL;
    return JS_NewObjectProtoClass(ctx, proto, class_id);
}

JSValue JS_NewObjectProto(JSContext* ctx, JSValueConst proto)
{
    return JS_NewObjectProtoClass(ctx, proto, JS_CLASS_OBJECT);
}

JSValue JS_NewArray(JSContext* ctx)
{
    return JS_NewObjectFromShape(ctx, js_dup_shape(ctx->array_shape),
        JS_CLASS_ARRAY, NULL);
}

JSValue JS_NewObject(JSContext* ctx)
{
    return JS_NewObjectProtoClass(ctx, ctx->class_proto[JS_CLASS_OBJECT], JS_CLASS_OBJECT);
}

static JSShape* js_obj_template_replay(JSContext* ctx, JSObject* p,
    const JSAtom* fields, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        JSProperty* pr = add_property(ctx, p, fields[i], JS_PROP_C_W_E);
        if (!pr)
            return NULL;
        pr->u.value = JS_UNDEFINED;
    }
    return js_dup_shape(p->shape);
}

static JSObjectTemplate* js_obj_template_build(JSContext* ctx, const JSAtom* fields,
    uint32_t field_count)
{
    JSObjectTemplate* tpl;
    JSValue tmp;
    uint32_t i;

    if (field_count == 0)
        return NULL;
    for (i = 0; i < field_count; i++) {
        uint32_t j;
        if (fields[i] == JS_ATOM_NULL)
            return NULL;
        for (j = 0; j < i; j++)
            if (fields[j] == fields[i])
                return NULL;
    }

    tmp = JS_NewObject(ctx);
    if (JS_IsException(tmp))
        return NULL;
    tpl = js_mallocz(ctx, sizeof(*tpl));
    if (!tpl) {
        JS_FreeValue(ctx, tmp);
        return NULL;
    }
    tpl->fields = js_malloc(ctx, sizeof(JSAtom) * field_count);
    if (!tpl->fields) {
        JS_FreeValue(ctx, tmp);
        js_free(ctx, tpl);
        return NULL;
    }
    tpl->n = field_count;
    for (i = 0; i < field_count; i++)
        tpl->fields[i] = JS_DupAtom(ctx, fields[i]);
    tpl->sh = js_obj_template_replay(ctx, JS_VALUE_GET_OBJ(tmp), tpl->fields,
        field_count);
    JS_FreeValue(ctx, tmp);
    if (!tpl->sh) {
        JS_FreeObjectTemplate(ctx, tpl);
        return NULL;
    }
    return tpl;
}

JSObjectTemplate* JS_NewObjectTemplate(JSContext* ctx, const JSAtom* fields,
    uint32_t field_count)
{
    BOOL had = JS_HasException(ctx);
    JSObjectTemplate* tpl = js_obj_template_build(ctx, fields, field_count);

    if (!tpl && !had)
        js_drop_catchable_exception(ctx);
    return tpl;
}

void JS_FreeObjectTemplate(JSContext* ctx, JSObjectTemplate* tpl)
{
    uint32_t i;
    if (!tpl)
        return;
    for (i = 0; i < tpl->n; i++)
        JS_FreeAtom(ctx, tpl->fields[i]);
    js_free(ctx, tpl->fields);
    js_free_shape_null(ctx->rt, tpl->sh);
    js_free(ctx, tpl);
}

void JS_FreeObjectTemplateRT(JSRuntime* rt, JSObjectTemplate* tpl)
{
    uint32_t i;
    if (!tpl)
        return;
    for (i = 0; i < tpl->n; i++)
        JS_FreeAtomRT(rt, tpl->fields[i]);
    js_free_rt(rt, tpl->fields);
    js_free_shape_null(rt, tpl->sh);
    js_free_rt(rt, tpl);
}

void JS_MarkObjectTemplate(JSRuntime* rt, JSObjectTemplate* tpl, JS_MarkFunc* mark_func)
{
    if (tpl && tpl->sh)
        mark_func(rt, &tpl->sh->header);
}

static JSShape* js_obj_template_shape(JSContext* ctx, JSObjectTemplate* tpl)
{
    JSObject* have = get_proto_obj(ctx->class_proto[JS_CLASS_OBJECT]);
    JSShape* sh;
    JSValue tmp;

    if (tpl->sh->proto == have)
        return tpl->sh;

    tmp = JS_NewObject(ctx);
    if (JS_IsException(tmp))
        return NULL;
    sh = js_obj_template_replay(ctx, JS_VALUE_GET_OBJ(tmp), tpl->fields, tpl->n);
    JS_FreeValue(ctx, tmp);
    if (!sh)
        return NULL;
    js_free_shape(ctx->rt, tpl->sh);
    tpl->sh = sh;
    return sh;
}

JSValue JS_NewObjectFromTemplate(JSContext* ctx, JSObjectTemplate* tpl)
{
    JSShape* sh = js_obj_template_shape(ctx, tpl);
    JSObject* p;
    uint32_t i;
    JSValue obj;

    if (!sh)
        return JS_EXCEPTION;
    obj = JS_NewObjectFromShape(ctx, js_dup_shape(sh), JS_CLASS_OBJECT, NULL);
    if (JS_IsException(obj))
        return obj;
    p = JS_VALUE_GET_OBJ(obj);
    for (i = 0; i < tpl->n; i++)
        p->prop[i].u.value = JS_UNDEFINED;
    return obj;
}

void JS_SetTemplateCell(JSContext* ctx, JSValueConst row, uint32_t i,
    JSValue v)
{
    JSObject* p;

    if (JS_VALUE_GET_TAG(row) != JS_TAG_OBJECT) {
        JS_FreeValue(ctx, v);
        return;
    }
    p = JS_VALUE_GET_OBJ(row);
    if (p->class_id != JS_CLASS_OBJECT || p->is_exotic
        || i >= p->shape->prop_count || p->shape->deleted_prop_count
        || (get_shape_prop(p->shape)[i].flags & JS_PROP_TMASK)) {
        JS_FreeValue(ctx, v);
        return;
    }
    JS_FreeValue(ctx, p->prop[i].u.value);
    p->prop[i].u.value = v;
}

static int js_function_set_properties(JSContext* ctx, JSValueConst func_obj,
    JSAtom name, int len)
{
    if (JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_length, JS_NewInt32(ctx, len),
            JS_PROP_CONFIGURABLE)
        < 0)
        return -1;
    return JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_name,
        JS_AtomToString(ctx, name), JS_PROP_CONFIGURABLE);
}

static JSValue js_new_anon_native_function(JSContext* ctx, JSClassID class_id,
    int length)
{
    JSValue obj;

    if (likely(ctx->native_func_shape)) {
        obj = JS_NewObjectFromShape(ctx, js_dup_shape(ctx->native_func_shape),
            class_id, NULL);
        if (likely(!JS_IsException(obj))) {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            p->prop[0].u.value = JS_NewInt32(ctx, length);
            p->prop[1].u.value = JS_AtomToString(ctx, JS_ATOM_empty_string);
        }
        return obj;
    }
    obj = JS_NewObjectProtoClass(ctx, ctx->function_proto, class_id);
    if (!JS_IsException(obj) && js_function_set_properties(ctx, obj, JS_ATOM_empty_string, length) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

JSValue js_new_anon_native_function__ext(JSContext* ctx, JSClassID class_id,
    int length)
{
    return js_new_anon_native_function(ctx, class_id, length);
}

BOOL js_class_has_bytecode(JSClassID class_id)
{
    return (class_id == JS_CLASS_BYTECODE_FUNCTION || class_id == JS_CLASS_GENERATOR_FUNCTION || class_id == JS_CLASS_ASYNC_FUNCTION || class_id == JS_CLASS_ASYNC_GENERATOR_FUNCTION);
}

static void js_method_set_home_object(JSContext* ctx, JSValueConst func_obj,
    JSValueConst home_obj)
{
    JSObject *p, *p1;
    JSFunctionBytecode* b;

    if (JS_VALUE_GET_TAG(func_obj) != JS_TAG_OBJECT)
        return;
    p = JS_VALUE_GET_OBJ(func_obj);
    if (!js_class_has_bytecode(p->class_id))
        return;
    b = p->u.func.function_bytecode;
    if (b->need_home_object) {
        p1 = p->u.func.home_object;
        if (p1) {
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p1));
        }
        if (JS_VALUE_GET_TAG(home_obj) == JS_TAG_OBJECT)
            p1 = JS_VALUE_GET_OBJ(JS_DupValue(ctx, home_obj));
        else
            p1 = NULL;
        p->u.func.home_object = p1;
    }
}

static JSValue js_get_function_name(JSContext* ctx, JSAtom name)
{
    JSValue name_str;

    name_str = JS_AtomToString(ctx, name);
    if (JS_AtomSymbolHasDescription(ctx, name)) {
        name_str = JS_ConcatString3(ctx, "[", name_str, "]");
    }
    return name_str;
}

static int js_method_set_properties(JSContext* ctx, JSValueConst func_obj,
    JSAtom name, int flags, JSValueConst home_obj)
{
    JSValue name_str;

    name_str = js_get_function_name(ctx, name);
    if (flags & JS_PROP_HAS_GET) {
        name_str = JS_ConcatString3(ctx, "get ", name_str, "");
    } else if (flags & JS_PROP_HAS_SET) {
        name_str = JS_ConcatString3(ctx, "set ", name_str, "");
    }
    if (JS_IsException(name_str))
        return -1;
    if (JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_name, name_str,
            JS_PROP_CONFIGURABLE)
        < 0)
        return -1;
    js_method_set_home_object(ctx, func_obj, home_obj);
    return 0;
}

static uint8_t js_cfunc_tc_iter_kind(JSCFunction* func, JSCFunctionEnum cproto, int magic)
{
    void* f = (void*)func;
    if (cproto != JS_CFUNC_generic_magic)
        return JS_TCI_NONE;
    if (f == (void*)js_array_every) {
        switch (magic) {
        case special_every:
            return JS_TCI_EVERY;
        case special_some:
            return JS_TCI_SOME;
        case special_forEach:
            return JS_TCI_FOREACH;
        case special_map:
            return JS_TCI_MAP;
        case special_filter:
            return JS_TCI_FILTER;
        default:
            return JS_TCI_NONE;
        }
    }
    if (f == (void*)js_array_find)
        return magic == ArrayFind ? JS_TCI_FIND : magic == ArrayFindIndex ? JS_TCI_FINDINDEX
                                                                          : JS_TCI_NONE;
    if (f == (void*)js_array_reduce && magic == special_reduce)
        return JS_TCI_REDUCE;
    return JS_TCI_NONE;
}

JSValue JS_NewCFunction3(JSContext* ctx, JSCFunction* func,
    const char* name,
    int length, JSCFunctionEnum cproto, int magic,
    JSValueConst proto_val, int n_fields)
{
    JSValue func_obj;
    JSObject* p;
    JSAtom name_atom;

    if (n_fields > 0) {
        func_obj = JS_NewObjectProtoClassAlloc(ctx, proto_val, JS_CLASS_C_FUNCTION, n_fields);
    } else {
        func_obj = JS_NewObjectProtoClass(ctx, proto_val, JS_CLASS_C_FUNCTION);
    }
    if (JS_IsException(func_obj))
        return func_obj;
    p = JS_VALUE_GET_OBJ(func_obj);
    p->u.cfunc.realm = JS_DupContext(ctx);
    p->u.cfunc.c_function.generic = func;
    p->u.cfunc.length = length;
    p->u.cfunc.cproto = cproto;
    p->u.cfunc.magic = magic;
    p->u.cfunc.tc_iter = js_cfunc_tc_iter_kind(func, cproto, magic);
    p->is_constructor = (cproto == JS_CFUNC_constructor || cproto == JS_CFUNC_constructor_magic || cproto == JS_CFUNC_constructor_or_func || cproto == JS_CFUNC_constructor_or_func_magic);
    if (!name)
        name = "";
    name_atom = JS_NewAtom(ctx, name);
    if (name_atom == JS_ATOM_NULL) {
        JS_FreeValue(ctx, func_obj);
        return JS_EXCEPTION;
    }
    if (js_function_set_properties(ctx, func_obj, name_atom, length) < 0) {
        JS_FreeAtom(ctx, name_atom);
        JS_FreeValue(ctx, func_obj);
        return JS_EXCEPTION;
    }
    JS_FreeAtom(ctx, name_atom);
    return func_obj;
}

JSValue JS_NewCFunction2(JSContext* ctx, JSCFunction* func,
    const char* name,
    int length, JSCFunctionEnum cproto, int magic)
{
    return JS_NewCFunction3(ctx, func, name, length, cproto, magic,
        ctx->function_proto, 0);
}

static void js_c_function_data_finalizer(JSRuntime* rt, JSValue val)
{
    JSCFunctionDataRecord* s = JS_GetOpaque(val, JS_CLASS_C_FUNCTION_DATA);
    int i;

    if (s) {
        for (i = 0; i < s->data_len; i++) {
            JS_FreeValueRT(rt, s->data[i]);
        }
        js_free_rt(rt, s);
    }
}

static void js_c_function_data_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSCFunctionDataRecord* s = JS_GetOpaque(val, JS_CLASS_C_FUNCTION_DATA);
    int i;

    if (s) {
        for (i = 0; i < s->data_len; i++) {
            JS_MarkValue(rt, s->data[i], mark_func);
        }
    }
}

static JSValue js_c_function_data_call(JSContext* ctx, JSValueConst func_obj,
    JSValueConst this_val,
    int argc, JSValueConst* argv, int flags)
{
    JSCFunctionDataRecord* s = JS_GetOpaque(func_obj, JS_CLASS_C_FUNCTION_DATA);
    JSValueConst* arg_buf;
    JSValue ret;
    int i;
    uint64_t taken0 = ctx->rt->uncatchable_events;
    JS_BOUNDARY_ENTER(ctx);

    if (unlikely(argc < s->length)) {
        if (js_check_stack_overflow(ctx->rt, (size_t)s->length * sizeof(arg_buf[0])))
            return JS_ThrowStackOverflow(ctx);
        arg_buf = alloca(sizeof(arg_buf[0]) * s->length);
        for (i = 0; i < argc; i++)
            arg_buf[i] = argv[i];
        for (i = argc; i < s->length; i++)
            arg_buf[i] = JS_UNDEFINED;
    } else {
        arg_buf = argv;
    }

    ret = s->func(ctx, this_val, argc, arg_buf, s->magic, s->data);
    if (unlikely(ctx->rt->uncatchable_events != taken0))
        ret = js_interrupt_swallowed(ctx, ret);
    JS_BOUNDARY_CHECK(ctx, ret);
    if (unlikely(JS_IsException(ret)) && JS_IsUninitialized(ctx->rt->current_exception))
        js_exception_lost(ctx);
    return ret;
}

JSValue JS_NewCFunctionData(JSContext* ctx, JSCFunctionData* func,
    int length, int magic, int data_len,
    JSValueConst* data)
{
    JSCFunctionDataRecord* s;
    JSValue func_obj;
    int i;

    func_obj = js_new_anon_native_function(ctx, JS_CLASS_C_FUNCTION_DATA, length);
    if (JS_IsException(func_obj))
        return func_obj;
    s = js_malloc(ctx, sizeof(*s) + data_len * sizeof(JSValue));
    if (!s) {
        JS_FreeValue(ctx, func_obj);
        return JS_EXCEPTION;
    }
    s->func = func;
    s->length = length;
    s->data_len = data_len;
    s->magic = magic;
    for (i = 0; i < data_len; i++)
        s->data[i] = JS_DupValue(ctx, data[i]);
    JS_SetOpaque(func_obj, s);
    return func_obj;
}

static JSContext* js_autoinit_get_realm(JSProperty* pr)
{
    return (JSContext*)(pr->u.init.realm_and_id & ~3);
}

static JSAutoInitIDEnum js_autoinit_get_id(JSProperty* pr)
{
    return pr->u.init.realm_and_id & 3;
}

static void js_autoinit_free(JSRuntime* rt, JSProperty* pr)
{
    JS_FreeContext(js_autoinit_get_realm(pr));
}

static void js_autoinit_mark(JSRuntime* rt, JSProperty* pr,
    JS_MarkFunc* mark_func)
{
    mark_func(rt, &js_autoinit_get_realm(pr)->header);
}

void free_property(JSRuntime* rt, JSProperty* pr, int prop_flags)
{
    if (unlikely(prop_flags & JS_PROP_TMASK)) {
        if ((prop_flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
            if (pr->u.getset.getter)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter));
            if (pr->u.getset.setter)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.setter));
        } else if ((prop_flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
            free_var_ref(rt, pr->u.var_ref);
        } else if ((prop_flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
            js_autoinit_free(rt, pr);
        }
    } else {
        JS_FreeValueRT(rt, pr->u.value);
    }
}

force_inline JSShapeProperty* find_own_property1(JSObject* p,
    JSAtom atom)
{
    JSShape* sh;
    JSShapeProperty *pr, *prop;
    intptr_t h;
    sh = p->shape;
    h = prop_hash_bucket(atom, sh->prop_hash_mask);
    h = sh->hash_table[h];
    prop = get_shape_prop(sh);
    while (h) {
        pr = &prop[h - 1];
        if (likely(pr->atom == atom)) {
            return pr;
        }
        h = pr->hash_next;
    }
    return NULL;
}

force_inline JSShapeProperty* find_own_property(JSProperty** ppr,
    JSObject* p,
    JSAtom atom)
{
    JSShape* sh;
    JSShapeProperty *pr, *prop;
    intptr_t h;
    sh = p->shape;
    h = prop_hash_bucket(atom, sh->prop_hash_mask);
    h = sh->hash_table[h];
    prop = get_shape_prop(sh);
    while (h) {
        pr = &prop[h - 1];
        if (likely(pr->atom == atom)) {
            *ppr = &p->prop[h - 1];
            return pr;
        }
        h = pr->hash_next;
    }
    *ppr = NULL;
    return NULL;
}

void set_cycle_flag(JSContext* ctx, JSValueConst obj)
{
}

void free_var_ref(JSRuntime* rt, JSVarRef* var_ref)
{
    if (var_ref) {
        assert(js_rc(var_ref)->ref_count > 0);
        if (--js_rc(var_ref)->ref_count == 0) {
            if (var_ref->is_detached) {
                JS_FreeValueRT(rt, var_ref->value);
            } else {
                JSStackFrame* sf = var_ref->stack_frame;
                assert(sf->var_refs[var_ref->var_ref_idx] == var_ref);
                sf->var_refs[var_ref->var_ref_idx] = NULL;
                if (sf->js_mode & JS_MODE_ASYNC) {
                    JSAsyncFunctionState* async_func = container_of(sf, JSAsyncFunctionState, frame);
                    async_func_free(rt, async_func);
                }
            }
            remove_gc_object(&var_ref->header);
            js_free_rt_fast(rt, var_ref);
        }
    }
}

static void js_array_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    int i;

    for (i = 0; i < p->u.array.count; i++) {
        JS_FreeValueRT(rt, p->u.array.u.values[i]);
    }
    js_fast_array_unhead(p);
#ifdef CONFIG_OBJ_POOL
    js_array_pool_free(rt, p);
#else
    js_free_rt(rt, p->u.array.u.values);
#endif
}

static void js_array_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    int i;

    for (i = 0; i < p->u.array.count; i++) {
        JS_MarkValue(rt, p->u.array.u.values[i], mark_func);
    }
}

static void js_object_data_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JS_FreeValueRT(rt, p->u.object_data);
    p->u.object_data = JS_UNDEFINED;
    if (p->class_id == JS_CLASS_DATE) {
        if (p->u.date.fields_cache != NULL) {
            js_date_cache_free(rt, p->u.date.fields_cache);
            p->u.date.fields_cache = NULL;
        }
    }
}

static void js_object_data_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JS_MarkValue(rt, p->u.object_data, mark_func);
}

static void js_c_function_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);

    if (p->u.cfunc.realm)
        JS_FreeContext(p->u.cfunc.realm);
}

static void js_c_function_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);

    if (p->u.cfunc.realm)
        mark_func(rt, &p->u.cfunc.realm->header);
}

void js_bytecode_function_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject *p1, *p = JS_VALUE_GET_OBJ(val);
    JSFunctionBytecode* b;
    JSVarRef** var_refs;
    int i;

    p1 = p->u.func.home_object;
    if (p1) {
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, p1));
    }
    b = p->u.func.function_bytecode;
    if (b) {
        var_refs = p->u.func.var_refs;
        if (var_refs) {
            for (i = 0; i < b->closure_var_count; i++)
                free_var_ref(rt, var_refs[i]);
            js_free_rt_fast(rt, var_refs);
        }
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b));
    }
}

void js_bytecode_function_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSVarRef** var_refs = p->u.func.var_refs;
    JSFunctionBytecode* b = p->u.func.function_bytecode;
    int i;

    if (p->u.func.home_object) {
        JS_MarkValue(rt, JS_MKPTR(JS_TAG_OBJECT, p->u.func.home_object),
            mark_func);
    }
    if (b) {
        if (var_refs) {
            for (i = 0; i < b->closure_var_count; i++) {
                JSVarRef* var_ref = var_refs[i];
                if (var_ref) {
                    mark_func(rt, &var_ref->header);
                }
            }
        }
        JS_MarkValue(rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b), mark_func);
    }
}

static void js_bound_function_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSBoundFunction* bf = p->u.bound_function;
    int i;

    JS_FreeValueRT(rt, bf->func_obj);
    JS_FreeValueRT(rt, bf->this_val);
    for (i = 0; i < bf->argc; i++) {
        JS_FreeValueRT(rt, bf->argv[i]);
    }
    js_free_rt(rt, bf);
}

static void js_bound_function_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSBoundFunction* bf = p->u.bound_function;
    int i;

    JS_MarkValue(rt, bf->func_obj, mark_func);
    JS_MarkValue(rt, bf->this_val, mark_func);
    for (i = 0; i < bf->argc; i++)
        JS_MarkValue(rt, bf->argv[i], mark_func);
}

static void js_for_in_iterator_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSForInIterator* it = p->u.for_in_iterator;
    int i;

    JS_FreeValueRT(rt, it->obj);
    if (!it->is_array) {
        for (i = 0; i < it->atom_count; i++) {
            JS_FreeAtomRT(rt, it->tab_atom[i].atom);
        }
        js_free_rt(rt, it->tab_atom);
    }
    js_free_rt(rt, it);
}

static void js_for_in_iterator_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSForInIterator* it = p->u.for_in_iterator;
    JS_MarkValue(rt, it->obj, mark_func);
}

static void free_object(JSRuntime* rt, JSObject* p)
{
    int i;
    JSClassFinalizer* finalizer;
    JSShape* sh;
    JSShapeProperty* pr;

    p->free_mark = 1;
    sh = p->shape;
    pr = get_shape_prop(sh);
#if CONFIG_FAST_PROP_TEARDOWN
    if (likely(sh->all_plain)) {
        JSProperty* pp = p->prop;
        for (i = 0; i < sh->prop_count; i++)
            JS_FreeValueRT(rt, pp[i].u.value);
    } else
#endif
        for (i = 0; i < sh->prop_count; i++) {
            free_property(rt, &p->prop[i], pr->flags);
            pr++;
        }
    js_free_rt_fast(rt, p->prop);
    js_free_shape(rt, sh);

    p->shape = NULL;
    p->prop = NULL;

    finalizer = rt->class_array[p->class_id].finalizer;
    if (finalizer)
        (*finalizer)(rt, JS_MKPTR(JS_TAG_OBJECT, p));

    p->class_id = 0;
    p->u.opaque = NULL;
    p->u.func.var_refs = NULL;
    p->u.func.home_object = NULL;

    remove_gc_object(&p->header);
    if (rt->gc_phase == JS_GC_PHASE_REMOVE_CYCLES) {
        if (js_rc(p)->ref_count == 0 && p->weakref_count == 0) {
#ifdef CONFIG_OBJ_POOL
            js_obj_pool_free(rt, p);
#else
            js_free_rt(rt, p);
#endif
        } else {
            list_add_tail(&p->header.link, &rt->gc_zero_ref_count_list);
        }
    } else {
        if (p->weakref_count == 0) {
#ifdef CONFIG_OBJ_POOL
            js_obj_pool_free(rt, p);
#else
            js_free_rt_fast(rt, p);
#endif
        } else {
            js_rc(p)->mark = 0;
        }
    }
}

static void free_gc_object(JSRuntime* rt, JSGCObjectHeader* gp)
{
    switch (js_rc(gp)->gc_obj_type) {
    case JS_GC_OBJ_TYPE_JS_OBJECT:
        free_object(rt, (JSObject*)gp);
        break;
    case JS_GC_OBJ_TYPE_FUNCTION_BYTECODE:
        free_function_bytecode(rt, (JSFunctionBytecode*)gp);
        break;
    case JS_GC_OBJ_TYPE_ASYNC_FUNCTION:
        __async_func_free(rt, (JSAsyncFunctionState*)gp);
        break;
    case JS_GC_OBJ_TYPE_MODULE:
        js_free_module_def(rt, (JSModuleDef*)gp);
        break;
    default:
        abort();
    }
}

static void free_zero_refcount(JSRuntime* rt)
{
    struct list_head* el;
    JSGCObjectHeader* p;

    rt->gc_phase = JS_GC_PHASE_DECREF;
    for (;;) {
        el = rt->gc_zero_ref_count_list.next;
        if (el == &rt->gc_zero_ref_count_list)
            break;
        p = list_entry(el, JSGCObjectHeader, link);
        assert(js_rc(p)->ref_count == 0);
        free_gc_object(rt, p);
    }
    rt->gc_phase = JS_GC_PHASE_NONE;
}

void free_zero_refcount__ext(JSRuntime* rt)
{
    free_zero_refcount(rt);
}

void __JS_FreeValueRT(JSRuntime* rt, JSValue v)
{
    uint32_t tag = JS_VALUE_GET_TAG(v);

#ifdef DUMP_FREE
    {
        printf("Freeing ");
        if (tag == JS_TAG_OBJECT) {
            JS_DumpObject(rt, JS_VALUE_GET_OBJ(v));
        } else {
            JS_DumpValueShort(rt, v);
            printf("\n");
        }
    }
#endif

    switch (tag) {
    case JS_TAG_OBJECT: {
        JSObject* p = JS_VALUE_GET_OBJ(v);
        if (likely(rt->gc_phase == JS_GC_PHASE_NONE)) {
            if (likely(p->weakref_count == 0)) {
                if (likely(p->class_id == JS_CLASS_OBJECT)) {
                    JSShape* sh = p->shape;
#if CONFIG_FAST_PROP_TEARDOWN
                    if (likely(sh->all_plain)) {
                        int i, n = sh->prop_count;
                        JSProperty* pp = p->prop;
                        p->free_mark = 1;
                        rt->gc_phase = JS_GC_PHASE_DECREF;
                        for (i = 0; i < n; i++)
                            JS_FreeValueRT(rt, pp[i].u.value);
                        js_free_rt_fast(rt, pp);
                        js_free_shape(rt, sh);
                        p->shape = NULL;
                        p->prop = NULL;
                        p->class_id = 0;
                        remove_gc_object(&p->header);
#ifdef CONFIG_OBJ_POOL
                        js_obj_pool_free(rt, p);
#else
                        js_free_rt_fast(rt, p);
#endif
                        if (unlikely(!list_empty(&rt->gc_zero_ref_count_list)))
                            free_zero_refcount(rt);
                        else
                            rt->gc_phase = JS_GC_PHASE_NONE;
                        break;
                    }
#endif
                } else if (p->class_id == JS_CLASS_ARRAY && p->fast_array) {
                    JSShape* sh = p->shape;
#if CONFIG_FAST_PROP_TEARDOWN
                    if (likely(sh->all_plain)) {
                        int i, n = sh->prop_count;
                        uint32_t cnt = p->u.array.count;
                        JSValue* vals = p->u.array.u.values;
                        JSProperty* pp = p->prop;
                        p->free_mark = 1;
                        rt->gc_phase = JS_GC_PHASE_DECREF;
                        for (uint32_t j = 0; j < cnt; j++)
                            JS_FreeValueRT(rt, vals[j]);
                        if (unlikely(p->u.array.head != 0))
                            js_fast_array_unhead(p);
#ifdef CONFIG_OBJ_POOL
                        js_array_pool_free(rt, p);
#else
                        js_free_rt_fast(rt, p->u.array.u.values);
#endif
                        for (i = 0; i < n; i++)
                            JS_FreeValueRT(rt, pp[i].u.value);
                        js_free_rt_fast(rt, pp);
                        js_free_shape(rt, sh);
                        p->shape = NULL;
                        p->prop = NULL;
                        p->class_id = 0;
                        remove_gc_object(&p->header);
#ifdef CONFIG_OBJ_POOL
                        js_obj_pool_free(rt, p);
#else
                        js_free_rt_fast(rt, p);
#endif
                        if (unlikely(!list_empty(&rt->gc_zero_ref_count_list)))
                            free_zero_refcount(rt);
                        else
                            rt->gc_phase = JS_GC_PHASE_NONE;
                        break;
                    }
#endif
                }
            }
            list_del(&p->header.link);
            list_add(&p->header.link, &rt->gc_zero_ref_count_list);
            js_rc(p)->mark = 1;
            free_zero_refcount(rt);
        } else if (rt->gc_phase != JS_GC_PHASE_REMOVE_CYCLES) {
            list_del(&p->header.link);
            list_add(&p->header.link, &rt->gc_zero_ref_count_list);
            js_rc(p)->mark = 1;
        }
    } break;
    case JS_TAG_FUNCTION_BYTECODE:
    case JS_TAG_MODULE: {
        JSGCObjectHeader* p = JS_VALUE_GET_PTR(v);
        if (rt->gc_phase != JS_GC_PHASE_REMOVE_CYCLES) {
            list_del(&p->link);
            list_add(&p->link, &rt->gc_zero_ref_count_list);
            js_rc(p)->mark = 1;
            if (rt->gc_phase == JS_GC_PHASE_NONE) {
                free_zero_refcount(rt);
            }
        }
    } break;
    case JS_TAG_STRING: {
        JSString* p = JS_VALUE_GET_STRING(v);
        if (p->atom_type) {
            JS_FreeAtomStruct(rt, p);
        } else if (p->is_slice) {
            JSString* parent = js_slice_parent(p);
            int parent_holds_ref = p->hash_next & 1;
#ifdef DUMP_LEAKS
            list_del(&p->link);
#endif
            js_free_rt_fast(rt, (uint8_t*)p - JS_SLICE_PREFIX_SIZE);
            if (parent_holds_ref)
                js_free_string(rt, parent);
        } else {
#ifdef DUMP_LEAKS
            list_del(&p->link);
#endif
            js_free_rt_fast(rt, p);
        }
    } break;
    case JS_TAG_STRING_ROPE: {
        JSStringRope* p = JS_VALUE_GET_STRING_ROPE(v);
        JS_FreeValueRT(rt, p->left);
        JS_FreeValueRT(rt, p->right);
        js_free_rt_fast(rt, p);
    } break;
    case JS_TAG_BIG_INT: {
        JSBigInt* p = JS_VALUE_GET_PTR(v);
        js_free_rt_fast(rt, p);
    } break;
    case JS_TAG_SYMBOL: {
        JSAtomStruct* p = JS_VALUE_GET_PTR(v);
        JS_FreeAtomStruct(rt, p);
    } break;
    default:
        abort();
    }
}

void __JS_FreeValue(JSContext* ctx, JSValue v)
{
    __JS_FreeValueRT(ctx->rt, v);
}

static void gc_remove_weak_objects(JSRuntime* rt)
{
    struct list_head* el;

    rt->gc_phase = JS_GC_PHASE_DECREF;

    list_for_each(el, &rt->weakref_list)
    {
        JSWeakRefHeader* wh = list_entry(el, JSWeakRefHeader, link);
        switch (wh->weakref_type) {
        case JS_WEAKREF_TYPE_MAP:
            map_delete_weakrefs(rt, wh);
            break;
        case JS_WEAKREF_TYPE_WEAKREF:
            weakref_delete_weakref(rt, wh);
            break;
        case JS_WEAKREF_TYPE_FINREC:
            finrec_delete_weakref(rt, wh);
            break;
        default:
            abort();
        }
    }

    rt->gc_phase = JS_GC_PHASE_NONE;
    free_zero_refcount(rt);
}

void add_gc_object(JSRuntime* rt, JSGCObjectHeader* h,
    JSGCObjectTypeEnum type)
{
    js_rc(h)->mark = 0;
    js_rc(h)->gc_obj_type = type;
    list_add_tail(&h->link, &rt->gc_obj_list);
}

void remove_gc_object(JSGCObjectHeader* h)
{
    list_del(&h->link);
}

static force_inline BOOL js_value_is_gc_obj(JSValueConst val)
{
    return (uint32_t)(JS_VALUE_GET_TAG(val) - JS_TAG_MODULE) <= (uint32_t)(JS_TAG_OBJECT - JS_TAG_MODULE);
}

void JS_MarkValue(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    if (js_value_is_gc_obj(val))
        mark_func(rt, JS_VALUE_GET_PTR(val));
}

static no_inline void mark_children_slow_props(JSRuntime* rt, JSObject* p, JSShape* sh,
    JS_MarkFunc* mark_func)
{
    JSShapeProperty* prs = get_shape_prop(sh);
    int i;
    for (i = 0; i < sh->prop_count; i++) {
        JSProperty* pr = &p->prop[i];
        if (prs->atom != JS_ATOM_NULL) {
            if (prs->flags & JS_PROP_TMASK) {
                if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
                    if (pr->u.getset.getter)
                        mark_func(rt, &pr->u.getset.getter->header);
                    if (pr->u.getset.setter)
                        mark_func(rt, &pr->u.getset.setter->header);
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
                    mark_func(rt, &pr->u.var_ref->header);
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
                    js_autoinit_mark(rt, pr, mark_func);
                }
            } else if (js_value_is_gc_obj(pr->u.value)) {
                mark_func(rt, JS_VALUE_GET_PTR(pr->u.value));
            }
        }
        prs++;
    }
}

static no_inline void mark_children_other(JSRuntime* rt, JSGCObjectHeader* gp,
    JS_MarkFunc* mark_func)
{
    switch (js_rc(gp)->gc_obj_type) {
    case JS_GC_OBJ_TYPE_FUNCTION_BYTECODE: {
        JSFunctionBytecode* b = (JSFunctionBytecode*)gp;
        int i;
        for (i = 0; i < b->cpool_count; i++) {
            JS_MarkValue(rt, b->cpool[i], mark_func);
        }
        if (b->realm)
            mark_func(rt, &b->realm->header);
#if CONFIG_PRESIZE_CTOR
        if (b->ctor_presize && b->ctor_presize->cached_shape)
            mark_func(rt, &b->ctor_presize->cached_shape->header);
        if (b->ctor_presize) {
            for (i = 0; i < b->ctor_presize->chain_n; i++)
                mark_func(rt, &b->ctor_presize->chain[i]->header);
        }
#endif
#if CONFIG_PRESIZE_LITERAL
        if (b->obj_presize) {
            int si;
            for (si = 0; si < b->obj_presize->site_count; si++)
                if (b->obj_presize->sites[si].cached_shape)
                    mark_func(rt,
                        &b->obj_presize->sites[si].cached_shape->header);
        }
#endif
    } break;
    case JS_GC_OBJ_TYPE_VAR_REF: {
        JSVarRef* var_ref = (JSVarRef*)gp;
        if (var_ref->is_detached) {
            JS_MarkValue(rt, *var_ref->pvalue, mark_func);
        } else {
            JSStackFrame* sf = var_ref->stack_frame;
            if (sf->js_mode & JS_MODE_ASYNC) {
                JSAsyncFunctionState* async_func = container_of(sf, JSAsyncFunctionState, frame);
                mark_func(rt, &async_func->header);
            }
        }
    } break;
    case JS_GC_OBJ_TYPE_ASYNC_FUNCTION: {
        JSAsyncFunctionState* s = (JSAsyncFunctionState*)gp;
        JSStackFrame* sf = &s->frame;
        JSValue* sp;

        if (!s->is_completed) {
            JS_MarkValue(rt, sf->cur_func, mark_func);
            JS_MarkValue(rt, s->this_val, mark_func);
            if (sf->cur_sp) {
                for (sp = sf->arg_buf; sp < sf->cur_sp; sp++)
                    JS_MarkValue(rt, *sp, mark_func);
            }
        }
        JS_MarkValue(rt, s->promise, mark_func);
        JS_MarkValue(rt, s->resume_handle, mark_func);
    } break;
    case JS_GC_OBJ_TYPE_JS_CONTEXT: {
        JSContext* ctx = (JSContext*)gp;
        JS_MarkContext(rt, ctx, mark_func);
    } break;
    case JS_GC_OBJ_TYPE_MODULE: {
        JSModuleDef* m = (JSModuleDef*)gp;
        js_mark_module_def(rt, m, mark_func);
    } break;
    default:
        abort();
    }
}

static force_inline void mark_children_inline(JSRuntime* rt, JSGCObjectHeader* gp,
    JS_MarkFunc* mark_func)
{
    uint8_t gtype = js_rc(gp)->gc_obj_type;
    if (likely(gtype == JS_GC_OBJ_TYPE_JS_OBJECT)) {
        JSObject* p = (JSObject*)gp;
        JSShape* sh = p->shape;
        mark_func(rt, &sh->header);
#if defined(CONFIG_FAST_PROP_TEARDOWN) && CONFIG_FAST_PROP_TEARDOWN
        if (likely(sh->all_plain)) {
            int i, n = sh->prop_count;
            JSProperty* prop = p->prop;
            for (i = 0; i < n; i++) {
                JSValue v = prop[i].u.value;
                if (js_value_is_gc_obj(v))
                    mark_func(rt, JS_VALUE_GET_PTR(v));
            }
        } else
#endif
        {
            mark_children_slow_props(rt, p, sh, mark_func);
        }
        if (p->class_id != JS_CLASS_OBJECT) {
            if (p->class_id == JS_CLASS_ARRAY && p->fast_array) {
                uint32_t i, cnt = p->u.array.count;
                JSValue* vals = p->u.array.u.values;
                for (i = 0; i < cnt; i++) {
                    JSValue v = vals[i];
                    if (js_value_is_gc_obj(v))
                        mark_func(rt, JS_VALUE_GET_PTR(v));
                }
            } else {
                JSClassGCMark* gc_mark = rt->class_array[p->class_id].gc_mark;
                if (gc_mark)
                    gc_mark(rt, JS_MKPTR(JS_TAG_OBJECT, p), mark_func);
            }
        }
        return;
    }
    if (gtype == JS_GC_OBJ_TYPE_SHAPE) {
        JSShape* sh = (JSShape*)gp;
        if (sh->proto != NULL)
            mark_func(rt, &sh->proto->header);
        return;
    }
    mark_children_other(rt, gp, mark_func);
}

static void gc_decref_child(JSRuntime* rt, JSGCObjectHeader* p)
{
    assert(js_rc(p)->ref_count > 0);
    js_rc(p)->ref_count--;
    if (js_rc(p)->ref_count == 0 && js_rc(p)->mark == 1) {
        list_del(&p->link);
        list_add_tail(&p->link, &rt->tmp_obj_list);
    }
}

static void gc_decref(JSRuntime* rt)
{
    struct list_head *el, *el1;
    JSGCObjectHeader* p;

    init_list_head(&rt->tmp_obj_list);

    list_for_each_safe(el, el1, &rt->gc_obj_list)
    {
        p = list_entry(el, JSGCObjectHeader, link);
        assert(js_rc(p)->mark == 0);
        mark_children_inline(rt, p, gc_decref_child);
        js_rc(p)->mark = 1;
        if (js_rc(p)->ref_count == 0) {
            list_del(&p->link);
            list_add_tail(&p->link, &rt->tmp_obj_list);
        }
    }
}

static void gc_scan_incref_child(JSRuntime* rt, JSGCObjectHeader* p)
{
    js_rc(p)->ref_count++;
    if (js_rc(p)->ref_count == 1) {
        list_del(&p->link);
        list_add_tail(&p->link, &rt->gc_obj_list);
        js_rc(p)->mark = 0;
    }
}

static void gc_scan_incref_child2(JSRuntime* rt, JSGCObjectHeader* p)
{
    js_rc(p)->ref_count++;
}

static void gc_scan(JSRuntime* rt)
{
    struct list_head* el;
    JSGCObjectHeader* p;

    list_for_each(el, &rt->gc_obj_list)
    {
        p = list_entry(el, JSGCObjectHeader, link);
        assert(js_rc(p)->ref_count > 0);
        js_rc(p)->mark = 0;
        mark_children_inline(rt, p, gc_scan_incref_child);
    }

    list_for_each(el, &rt->tmp_obj_list)
    {
        p = list_entry(el, JSGCObjectHeader, link);
        mark_children_inline(rt, p, gc_scan_incref_child2);
    }
}

static void gc_free_cycles(JSRuntime* rt)
{
    struct list_head *el, *el1;
    JSGCObjectHeader* p;
#ifdef DUMP_GC_FREE
    BOOL header_done = FALSE;
#endif

    rt->gc_phase = JS_GC_PHASE_REMOVE_CYCLES;

    for (;;) {
        el = rt->tmp_obj_list.next;
        if (el == &rt->tmp_obj_list)
            break;
        p = list_entry(el, JSGCObjectHeader, link);
        switch (js_rc(p)->gc_obj_type) {
        case JS_GC_OBJ_TYPE_JS_OBJECT:
        case JS_GC_OBJ_TYPE_FUNCTION_BYTECODE:
        case JS_GC_OBJ_TYPE_ASYNC_FUNCTION:
        case JS_GC_OBJ_TYPE_MODULE:
#ifdef DUMP_GC_FREE
            if (!header_done) {
                printf("Freeing cycles:\n");
                JS_DumpObjectHeader(rt);
                header_done = TRUE;
            }
            JS_DumpGCObject(rt, p);
#endif
            free_gc_object(rt, p);
            break;
        default:
            list_del(&p->link);
            list_add_tail(&p->link, &rt->gc_zero_ref_count_list);
            break;
        }
    }
    rt->gc_phase = JS_GC_PHASE_NONE;

    list_for_each_safe(el, el1, &rt->gc_zero_ref_count_list)
    {
        p = list_entry(el, JSGCObjectHeader, link);
        assert(js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_JS_OBJECT || js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_FUNCTION_BYTECODE || js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_ASYNC_FUNCTION || js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_MODULE || js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_JS_CONTEXT);
        if (js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_JS_OBJECT && ((JSObject*)p)->weakref_count != 0) {
            js_rc(p)->mark = 0;
#ifdef CONFIG_OBJ_POOL
        } else if (js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_JS_OBJECT) {
            js_obj_pool_free(rt, (JSObject*)p);
#endif
        } else {
            js_free_rt(rt, p);
        }
    }

    init_list_head(&rt->gc_zero_ref_count_list);
}

static BOOL gc_exit_finalize(JSRuntime* rt)
{
    struct list_head *el, done;
    JSGCObjectHeader* p;

    gc_decref(rt);
    if (!list_empty(&rt->gc_obj_list)) {
        gc_scan(rt);
        gc_free_cycles(rt);
        js_malloc_flush_quick(&rt->malloc_ctx);
        return FALSE;
    }
    gc_scan(rt);
    init_list_head(&done);
    rt->gc_phase = JS_GC_PHASE_REMOVE_CYCLES;
    while ((el = rt->tmp_obj_list.next) != &rt->tmp_obj_list) {
        list_del(el);
        list_add_tail(el, &done);
        p = list_entry(el, JSGCObjectHeader, link);
        if (js_rc(p)->gc_obj_type == JS_GC_OBJ_TYPE_JS_OBJECT) {
            JSObject* o = (JSObject*)p;
            JSClassFinalizer* finalizer;
            if (o->class_id >= JS_CLASS_INIT_COUNT && (finalizer = rt->class_array[o->class_id].finalizer)) {
                o->free_mark = 1;
                finalizer(rt, JS_MKPTR(JS_TAG_OBJECT, o));
            }
        }
    }
    rt->gc_phase = JS_GC_PHASE_NONE;
    init_list_head(&rt->tmp_obj_list);
    init_list_head(&rt->gc_zero_ref_count_list);
    return TRUE;
}

static void JS_RunGCInternal(JSRuntime* rt, BOOL remove_weak_objects)
{
    if (remove_weak_objects) {
        gc_remove_weak_objects(rt);
    }

    gc_decref(rt);

    gc_scan(rt);

    gc_free_cycles(rt);

    js_malloc_flush_quick(&rt->malloc_ctx);
}

void JS_RunGC(JSRuntime* rt)
{
    JS_RunGCInternal(rt, TRUE);
}

BOOL JS_IsLiveObject(JSRuntime* rt, JSValueConst obj)
{
    JSObject* p;
    if (!JS_IsObject(obj))
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    return !p->free_mark;
}

static void compute_value_size(JSValueConst val, JSMemoryUsage_helper* hp);

static void compute_jsstring_size(JSString* str, JSMemoryUsage_helper* hp)
{
    if (!str->atom_type) {
        double s_ref_count = js_rc(str)->ref_count;
        hp->str_count += 1 / s_ref_count;
        if (unlikely(str->is_slice)) {
            hp->str_size += ((JS_SLICE_PREFIX_SIZE + sizeof(*str)) / s_ref_count);
            str = js_slice_parent(str);
            if (str->atom_type) {
                return;
            }
            s_ref_count = js_rc(str)->ref_count;
        }
        hp->str_size += ((sizeof(*str) + (str->len << str->is_wide_char) + 1 - str->is_wide_char) / s_ref_count);
    }
}

static void compute_bytecode_size(JSFunctionBytecode* b, JSMemoryUsage_helper* hp)
{
    int memory_used_count, js_func_size, i;

    memory_used_count = 0;
    js_func_size = offsetof(JSFunctionBytecode, debug);
    if (b->vardefs) {
        js_func_size += (b->arg_count + b->var_count) * sizeof(*b->vardefs);
    }
    if (b->cpool) {
        js_func_size += b->cpool_count * sizeof(*b->cpool);
        for (i = 0; i < b->cpool_count; i++) {
            JSValueConst val = b->cpool[i];
            compute_value_size(val, hp);
        }
    }
    if (b->closure_var) {
        js_func_size += b->closure_var_count * sizeof(*b->closure_var);
    }
    if (!b->read_only_bytecode && b->byte_code_buf) {
        hp->js_func_code_size += b->byte_code_len;
    }
    if (b->has_debug) {
        js_func_size += sizeof(*b) - offsetof(JSFunctionBytecode, debug);
        if (b->debug.source) {
            memory_used_count++;
            js_func_size += b->debug.source_len + 1;
        }
        if (b->debug.pc2line_len) {
            memory_used_count++;
            hp->js_func_pc2line_count += 1;
            hp->js_func_pc2line_size += b->debug.pc2line_len;
        }
    }
    hp->js_func_size += js_func_size;
    hp->js_func_count += 1;
    hp->memory_used_count += memory_used_count;
}

static void compute_value_size(JSValueConst val, JSMemoryUsage_helper* hp)
{
    switch (JS_VALUE_GET_TAG(val)) {
    case JS_TAG_STRING:
        compute_jsstring_size(JS_VALUE_GET_STRING(val), hp);
        break;
    case JS_TAG_BIG_INT:
        break;
    }
}

void JS_ComputeMemoryUsage(JSRuntime* rt, JSMemoryUsage* s)
{
    struct list_head *el, *el1;
    int i;
    JSMemoryUsage_helper mem = { 0 }, *hp = &mem;

    memset(s, 0, sizeof(*s));
    s->malloc_count = rt->malloc_ctx.malloc_state.malloc_count;
    s->malloc_size = rt->malloc_ctx.malloc_state.malloc_size;

    s->memory_used_count = 2;
    s->memory_used_size = sizeof(JSRuntime) + sizeof(JSValue) * rt->class_count;

    list_for_each(el, &rt->context_list)
    {
        JSContext* ctx = list_entry(el, JSContext, link);
        JSShape* sh = ctx->array_shape;
        s->memory_used_count += 2;
        s->memory_used_size += sizeof(JSContext) + sizeof(JSValue) * rt->class_count;
        s->binary_object_count += ctx->binary_object_count;
        s->binary_object_size += ctx->binary_object_size;

        if (sh && !sh->is_hashed) {
            int hash_size = sh->prop_hash_mask + 1;
            s->shape_count++;
            s->shape_size += get_shape_size(hash_size, sh->prop_size);
        }
        list_for_each(el1, &ctx->loaded_modules)
        {
            JSModuleDef* m = list_entry(el1, JSModuleDef, link);
            s->memory_used_count += 1;
            s->memory_used_size += sizeof(*m);
            if (m->req_module_entries) {
                s->memory_used_count += 1;
                s->memory_used_size += m->req_module_entries_count * sizeof(*m->req_module_entries);
            }
            if (m->export_entries) {
                s->memory_used_count += 1;
                s->memory_used_size += m->export_entries_count * sizeof(*m->export_entries);
                for (i = 0; i < m->export_entries_count; i++) {
                    JSExportEntry* me = &m->export_entries[i];
                    if (me->export_type == JS_EXPORT_TYPE_LOCAL && me->u.local.var_ref) {
                        s->memory_used_count += 1;
                        compute_value_size(me->u.local.var_ref->value, hp);
                    }
                }
            }
            if (m->star_export_entries) {
                s->memory_used_count += 1;
                s->memory_used_size += m->star_export_entries_count * sizeof(*m->star_export_entries);
            }
            if (m->import_entries) {
                s->memory_used_count += 1;
                s->memory_used_size += m->import_entries_count * sizeof(*m->import_entries);
            }
            compute_value_size(m->module_ns, hp);
            compute_value_size(m->func_obj, hp);
        }
    }

    list_for_each(el, &rt->gc_obj_list)
    {
        JSGCObjectHeader* gp = list_entry(el, JSGCObjectHeader, link);
        JSObject* p;
        JSShape* sh;
        JSShapeProperty* prs;

        if (js_rc(gp)->gc_obj_type == JS_GC_OBJ_TYPE_FUNCTION_BYTECODE) {
            compute_bytecode_size((JSFunctionBytecode*)gp, hp);
            continue;
        } else if (js_rc(gp)->gc_obj_type != JS_GC_OBJ_TYPE_JS_OBJECT) {
            continue;
        }
        p = (JSObject*)gp;
        sh = p->shape;
        s->obj_count++;
        if (p->prop) {
            s->memory_used_count++;
            s->prop_size += sh->prop_size * sizeof(*p->prop);
            s->prop_count += sh->prop_count;
            prs = get_shape_prop(sh);
            for (i = 0; i < sh->prop_count; i++) {
                JSProperty* pr = &p->prop[i];
                if (prs->atom != JS_ATOM_NULL && !(prs->flags & JS_PROP_TMASK)) {
                    compute_value_size(pr->u.value, hp);
                }
                prs++;
            }
        }
        if (!sh->is_hashed) {
            int hash_size = sh->prop_hash_mask + 1;
            s->shape_count++;
            s->shape_size += get_shape_size(hash_size, sh->prop_size);
        }

        switch (p->class_id) {
        case JS_CLASS_ARRAY:
        case JS_CLASS_ARGUMENTS:
            s->array_count++;
            if (p->fast_array) {
                s->fast_array_count++;
                if (p->u.array.u.values) {
                    s->memory_used_count++;
                    s->memory_used_size += p->u.array.count * sizeof(*p->u.array.u.values);
                    s->fast_array_elements += p->u.array.count;
                    for (i = 0; i < p->u.array.count; i++) {
                        compute_value_size(p->u.array.u.values[i], hp);
                    }
                }
            }
            break;
        case JS_CLASS_MAPPED_ARGUMENTS:
            if (p->fast_array) {
                s->fast_array_count++;
                if (p->u.array.u.values) {
                    s->memory_used_count++;
                    s->memory_used_size += p->u.array.count * sizeof(*p->u.array.u.var_refs);
                    s->fast_array_elements += p->u.array.count;
                    for (i = 0; i < p->u.array.count; i++) {
                        compute_value_size(*p->u.array.u.var_refs[i]->pvalue, hp);
                    }
                }
            }
            break;
        case JS_CLASS_NUMBER:
        case JS_CLASS_STRING:
        case JS_CLASS_BOOLEAN:
        case JS_CLASS_SYMBOL:
        case JS_CLASS_DATE:
        case JS_CLASS_BIG_INT:
            compute_value_size(p->u.object_data, hp);
            break;
        case JS_CLASS_C_FUNCTION:
            s->c_func_count++;
            break;
        case JS_CLASS_BYTECODE_FUNCTION: {
            JSFunctionBytecode* b = p->u.func.function_bytecode;
            JSVarRef** var_refs = p->u.func.var_refs;
            if (var_refs) {
                s->memory_used_count++;
                s->js_func_size += b->closure_var_count * sizeof(*var_refs);
                for (i = 0; i < b->closure_var_count; i++) {
                    if (var_refs[i]) {
                        double ref_count = js_rc(var_refs[i])->ref_count;
                        s->memory_used_count += 1 / ref_count;
                        s->js_func_size += sizeof(*var_refs[i]) / ref_count;
                        if (var_refs[i]->pvalue == &var_refs[i]->value) {
                            compute_value_size(var_refs[i]->value, hp);
                        }
                    }
                }
            }
        } break;
        case JS_CLASS_BOUND_FUNCTION: {
            JSBoundFunction* bf = p->u.bound_function;
            for (i = 0; i < bf->argc; i++) {
                compute_value_size(bf->argv[i], hp);
            }
            s->memory_used_count += 1;
            s->memory_used_size += sizeof(*bf) + bf->argc * sizeof(*bf->argv);
        } break;
        case JS_CLASS_C_FUNCTION_DATA: {
            JSCFunctionDataRecord* fd = p->u.c_function_data_record;
            if (fd) {
                for (i = 0; i < fd->data_len; i++) {
                    compute_value_size(fd->data[i], hp);
                }
                s->memory_used_count += 1;
                s->memory_used_size += sizeof(*fd) + fd->data_len * sizeof(*fd->data);
            }
        } break;
        case JS_CLASS_REGEXP:
            compute_jsstring_size(p->u.regexp.pattern, hp);
            compute_jsstring_size(p->u.regexp.bytecode, hp);
            break;

        case JS_CLASS_FOR_IN_ITERATOR: {
            JSForInIterator* it = p->u.for_in_iterator;
            if (it) {
                compute_value_size(it->obj, hp);
                s->memory_used_count += 1;
                s->memory_used_size += sizeof(*it);
            }
        } break;
        case JS_CLASS_ARRAY_BUFFER:
        case JS_CLASS_SHARED_ARRAY_BUFFER: {
            JSArrayBuffer* abuf = p->u.array_buffer;
            if (abuf) {
                s->memory_used_count += 1;
                s->memory_used_size += sizeof(*abuf);
                if (abuf->data) {
                    s->memory_used_count += 1;
                    s->memory_used_size += abuf->byte_length;
                }
            }
        } break;
        case JS_CLASS_GENERATOR:
        case JS_CLASS_UINT8C_ARRAY:
        case JS_CLASS_INT8_ARRAY:
        case JS_CLASS_UINT8_ARRAY:
        case JS_CLASS_INT16_ARRAY:
        case JS_CLASS_UINT16_ARRAY:
        case JS_CLASS_INT32_ARRAY:
        case JS_CLASS_UINT32_ARRAY:
        case JS_CLASS_BIG_INT64_ARRAY:
        case JS_CLASS_BIG_UINT64_ARRAY:
        case JS_CLASS_FLOAT16_ARRAY:
        case JS_CLASS_FLOAT32_ARRAY:
        case JS_CLASS_FLOAT64_ARRAY:
        case JS_CLASS_DATAVIEW:
        case JS_CLASS_MAP:
        case JS_CLASS_SET:
        case JS_CLASS_WEAKMAP:
        case JS_CLASS_WEAKSET:
        case JS_CLASS_MAP_ITERATOR:
        case JS_CLASS_SET_ITERATOR:
        case JS_CLASS_ARRAY_ITERATOR:
        case JS_CLASS_STRING_ITERATOR:
        case JS_CLASS_PROXY:
        case JS_CLASS_PROMISE:
        case JS_CLASS_PROMISE_RESOLVE_FUNCTION:
        case JS_CLASS_PROMISE_REJECT_FUNCTION:
        case JS_CLASS_ASYNC_FUNCTION_RESOLVE:
        case JS_CLASS_ASYNC_FUNCTION_REJECT:
        case JS_CLASS_ASYNC_FROM_SYNC_ITERATOR:
        case JS_CLASS_ASYNC_GENERATOR:
        default:
            if (p->u.opaque) {
                s->memory_used_count += 1;
            }
            break;
        }
    }
    s->obj_size += s->obj_count * sizeof(JSObject);

    s->memory_used_count++;
    s->memory_used_size += sizeof(rt->shape_hash[0]) * rt->shape_hash_size;
    for (i = 0; i < rt->shape_hash_size; i++) {
        JSShape* sh;
        for (sh = rt->shape_hash[i]; sh != NULL; sh = sh->shape_hash_next) {
            int hash_size = sh->prop_hash_mask + 1;
            s->shape_count++;
            s->shape_size += get_shape_size(hash_size, sh->prop_size);
        }
    }

    s->memory_used_count += 2;
    s->atom_count = rt->atom_count;
    s->atom_size = sizeof(rt->atom_array[0]) * rt->atom_size + sizeof(rt->atom_hash[0]) * rt->atom_hash_size;
    for (i = 0; i < rt->atom_size; i++) {
        JSAtomStruct* p = rt->atom_array[i];
        if (!atom_is_free(p)) {
            s->atom_size += (sizeof(*p) + (p->len << p->is_wide_char) + 1 - p->is_wide_char);
        }
    }
    s->str_count = round(mem.str_count);
    s->str_size = round(mem.str_size);
    s->js_func_count = mem.js_func_count;
    s->js_func_size = round(mem.js_func_size);
    s->js_func_code_size = mem.js_func_code_size;
    s->js_func_pc2line_count = mem.js_func_pc2line_count;
    s->js_func_pc2line_size = mem.js_func_pc2line_size;
    s->memory_used_count += round(mem.memory_used_count) + s->atom_count + s->str_count + s->obj_count + s->shape_count + s->js_func_count + s->js_func_pc2line_count;
    s->memory_used_size += s->atom_size + s->str_size + s->obj_size + s->prop_size + s->shape_size + s->js_func_size + s->js_func_code_size + s->js_func_pc2line_size;
}

JSValue JS_GetGlobalObject(JSContext* ctx)
{
    return JS_DupValue(ctx, ctx->global_obj);
}

#if defined(__SANITIZE_ADDRESS__)
void __sanitizer_print_stack_trace(void);

static void js_throw_check_uncatchable(JSRuntime* rt, JSValueConst obj)
{
    JSValueConst cur = rt->current_exception;
    if (!rt->current_exception_is_uncatchable || JS_IsUninitialized(cur))
        return;
    if (JS_VALUE_GET_TAG(cur) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_PTR(cur) == JS_VALUE_GET_PTR(obj))
        return;
    fprintf(stderr, "JS_Throw: a pending uncatchable exception was overwritten\n");
    __sanitizer_print_stack_trace();
    abort();
}
#endif

JSValue JS_Throw(JSContext* ctx, JSValue obj)
{
    JSRuntime* rt = ctx->rt;
#if defined(__SANITIZE_ADDRESS__)
    js_throw_check_uncatchable(rt, obj);
#endif
    JS_FreeValue(ctx, rt->current_exception);
    rt->current_exception = obj;
    rt->current_exception_is_uncatchable = FALSE;
    return JS_EXCEPTION;
}

void js_exception_lost(JSContext* ctx)
{
    JS_ThrowInternalError(ctx, "exception lost: a native function returned an exception without throwing one");
}

JSValue js_interrupt_swallowed(JSContext* ctx, JSValue ret)
{
    if (JS_IsException(ret)) {
        if (js_exception_uncatchable(ctx))
            return ret;
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else {
        JS_FreeValue(ctx, ret);
        if (js_exception_uncatchable(ctx))
            return JS_EXCEPTION;
    }
    JS_ThrowInterrupted(ctx);
    return JS_EXCEPTION;
}

#if defined(__SANITIZE_ADDRESS__)
void js_boundary_enter(JSContext* ctx)
{
    if (!js_exception_uncatchable(ctx))
        return;
    fprintf(stderr, "native boundary: entered with an uncatchable exception already pending (the caller called JS with it pending)\n");
    __sanitizer_print_stack_trace();
    abort();
}

void js_boundary_check(JSContext* ctx, JSValueConst ret)
{
    if (JS_IsException(ret) || !js_exception_uncatchable(ctx))
        return;
    fprintf(stderr, "native boundary: a normal return with an uncatchable exception pending and no raise counted\n");
    __sanitizer_print_stack_trace();
    abort();
}
#endif

JSValue JS_GetException(JSContext* ctx)
{
    JSValue val;
    JSRuntime* rt = ctx->rt;
    val = rt->current_exception;
    rt->uncatchable_taken += rt->current_exception_is_uncatchable && !JS_IsUninitialized(val);
    rt->current_exception = JS_UNINITIALIZED;
    return val;
}

JS_BOOL JS_HasException(JSContext* ctx)
{
    return !JS_IsUninitialized(ctx->rt->current_exception);
}

void dbuf_put_leb128(DynBuf* s, uint32_t v)
{
    uint32_t a;
    for (;;) {
        a = v & 0x7f;
        v >>= 7;
        if (v != 0) {
            dbuf_putc(s, a | 0x80);
        } else {
            dbuf_putc(s, a);
            break;
        }
    }
}

void dbuf_put_sleb128(DynBuf* s, int32_t v1)
{
    uint32_t v = v1;
    dbuf_put_leb128(s, (2 * v) ^ -(v >> 31));
}

int get_leb128(uint32_t* pval, const uint8_t* buf,
    const uint8_t* buf_end)
{
    const uint8_t* ptr = buf;
    uint32_t v, a, i;
    v = 0;
    for (i = 0; i < 5; i++) {
        if (unlikely(ptr >= buf_end))
            break;
        a = *ptr++;
        v |= (a & 0x7f) << (i * 7);
        if (!(a & 0x80)) {
            *pval = v;
            return ptr - buf;
        }
    }
    *pval = 0;
    return -1;
}

int get_sleb128(int32_t* pval, const uint8_t* buf,
    const uint8_t* buf_end)
{
    int ret;
    uint32_t val;
    ret = get_leb128(&val, buf, buf_end);
    if (ret < 0) {
        *pval = 0;
        return -1;
    }
    *pval = (val >> 1) ^ -(val & 1);
    return ret;
}

static int find_line_num(JSContext* ctx, JSFunctionBytecode* b,
    uint32_t pc_value, int* pcol_num)
{
    const uint8_t *p_end, *p;
    int new_line_num, line_num, pc, v, ret, new_col_num, col_num;
    uint32_t val;
    unsigned int op;

    if (!b->has_debug || !b->debug.pc2line_buf)
        goto fail;

    p = b->debug.pc2line_buf;
    p_end = p + b->debug.pc2line_len;

    ret = get_leb128(&val, p, p_end);
    if (ret < 0)
        goto fail;
    p += ret;
    line_num = val + 1;

    ret = get_leb128(&val, p, p_end);
    if (ret < 0)
        goto fail;
    p += ret;
    col_num = val + 1;

    if (pc_value != -1) {
        pc = 0;
        while (p < p_end) {
            op = *p++;
            if (op == 0) {
                ret = get_leb128(&val, p, p_end);
                if (ret < 0)
                    goto fail;
                pc += val;
                p += ret;
                ret = get_sleb128(&v, p, p_end);
                if (ret < 0)
                    goto fail;
                p += ret;
                new_line_num = line_num + v;
            } else {
                op -= PC2LINE_OP_FIRST;
                pc += (op / PC2LINE_RANGE);
                new_line_num = line_num + (op % PC2LINE_RANGE) + PC2LINE_BASE;
            }
            if (likely(p < p_end && *p < 0x80)) {
                uint32_t zb = *p++;
                v = (int)((zb >> 1) ^ (0u - (zb & 1u)));
            } else {
                ret = get_sleb128(&v, p, p_end);
                if (ret < 0)
                    goto fail;
                p += ret;
            }
            new_col_num = col_num + v;

            if (pc_value < pc)
                goto done;
            line_num = new_line_num;
            col_num = new_col_num;
        }
    }
done:
    *pcol_num = col_num;
    return line_num;
fail:
    *pcol_num = 0;
    return 0;
}

static JSString* get_prop_js_string(JSValueConst obj, JSAtom prop)
{
    JSObject* p;
    JSProperty* pr;
    JSShapeProperty* prs;
    JSValueConst val;

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return NULL;
    p = JS_VALUE_GET_OBJ(obj);
    prs = find_own_property(&pr, p, prop);
    if (!prs) {
        p = p->shape->proto;
        if (!p)
            return NULL;
        prs = find_own_property(&pr, p, prop);
        if (!prs)
            return NULL;
    }

    if ((prs->flags & JS_PROP_TMASK) != JS_PROP_NORMAL)
        return NULL;
    val = pr->u.value;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_STRING)
        return NULL;
    return JS_VALUE_GET_STRING(val);
}

static const char* get_prop_string(JSContext* ctx, JSValueConst obj, JSAtom prop)
{
    JSString* s = get_prop_js_string(obj, prop);
    return s ? JS_ToCString(ctx, JS_MKPTR(JS_TAG_STRING, s)) : NULL;
}

static inline BOOL bt_is_clean_ascii(const uint8_t* s, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++) {
        if (unlikely(s[i] == 0 || s[i] >= 0x80))
            return FALSE;
    }
    return TRUE;
}

typedef struct {
    char* buf;
    size_t len;
    size_t cap;
    BOOL heap;
    BOOL err;
    BOOL ascii;
    char sbuf[512];
} BTBuf;

static void bt_buf_init(BTBuf* b)
{
    b->buf = b->sbuf;
    b->len = 0;
    b->cap = sizeof(b->sbuf);
    b->heap = FALSE;
    b->err = FALSE;
    b->ascii = TRUE;
}

static void bt_buf_free(JSContext* ctx, BTBuf* b)
{
    if (b->heap)
        js_free_rt(ctx->rt, b->buf);
}

static no_inline BOOL bt_buf_grow(JSContext* ctx, BTBuf* b, size_t add)
{
    size_t need = b->len + add;
    size_t ncap = b->cap * 2;
    char* nb;
    if (b->err)
        return FALSE;
    if (ncap < need)
        ncap = need + 64;
    if (!b->heap) {
        nb = js_malloc_rt(ctx->rt, ncap);
        if (!nb) {
            b->err = TRUE;
            return FALSE;
        }
        memcpy(nb, b->buf, b->len);
        b->heap = TRUE;
    } else {
        nb = js_realloc_rt(ctx->rt, b->buf, ncap);
        if (!nb) {
            b->err = TRUE;
            return FALSE;
        }
    }
    b->buf = nb;
    b->cap = ncap;
    return TRUE;
}

static inline void bt_put(JSContext* ctx, BTBuf* b, const char* s, size_t n)
{
    if (unlikely(b->len + n > b->cap) && !bt_buf_grow(ctx, b, n))
        return;
    memcpy(b->buf + b->len, s, n);
    b->len += n;
}

static inline void bt_putc(JSContext* ctx, BTBuf* b, char c)
{
    if (unlikely(b->len + 1 > b->cap) && !bt_buf_grow(ctx, b, 1))
        return;
    b->buf[b->len++] = c;
}

static inline void bt_put_cstr(JSContext* ctx, BTBuf* b, const char* s)
{
    size_t n = strlen(s);
    size_t i;
    for (i = 0; i < n; i++) {
        if ((unsigned char)s[i] >= 0x80) {
            b->ascii = FALSE;
            break;
        }
    }
    bt_put(ctx, b, s, n);
}

static void bt_put_int(JSContext* ctx, BTBuf* b, int v)
{
    char tmp[16];
    char* q = tmp + sizeof(tmp);
    uint32_t u;
    BOOL neg = v < 0;
    u = neg ? (0u - (uint32_t)v) : (uint32_t)v;
    do {
        *--q = (char)('0' + (u % 10));
        u /= 10;
    } while (u);
    if (neg)
        *--q = '-';
    bt_put(ctx, b, q, (size_t)(tmp + sizeof(tmp) - q));
}

static void build_backtrace_held(JSContext* ctx, JSValueConst error_obj,
    const char* filename, int line_num, int col_num,
    int backtrace_flags)
{
    JSStackFrame* sf;
    JSValue str;
    BTBuf b;
    JSObject* p;

    if (!JS_IsObject(error_obj))
        return;

    bt_buf_init(&b);
    if (filename) {
        bt_put(ctx, &b, "    at ", 7);
        bt_put_cstr(ctx, &b, filename);
        if (line_num != -1) {
            bt_putc(ctx, &b, ':');
            bt_put_int(ctx, &b, line_num);
            bt_putc(ctx, &b, ':');
            bt_put_int(ctx, &b, col_num);
        }
        bt_putc(ctx, &b, '\n');
        str = JS_NewStringWtf8(ctx, filename);
        if (JS_IsException(str)) {
            bt_buf_free(ctx, &b);
            return;
        }
        if (JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_fileName, str,
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0
            || JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_lineNumber, JS_NewInt32(ctx, line_num),
                   JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0
            || JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_columnNumber, JS_NewInt32(ctx, col_num),
                   JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0) {
            bt_buf_free(ctx, &b);
            return;
        }
    }
    for (sf = ctx->rt->current_stack_frame; sf != NULL; sf = sf->prev_frame) {
        JSString* fn_str;
        if (sf->js_mode & JS_MODE_BACKTRACE_BARRIER)
            break;
        if (backtrace_flags & JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL) {
            backtrace_flags &= ~JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL;
            continue;
        }
        bt_put(ctx, &b, "    at ", 7);
        fn_str = get_prop_js_string(sf->cur_func, JS_ATOM_name);
        if (!fn_str || fn_str->len == 0) {
            bt_put(ctx, &b, "<anonymous>", 11);
        } else if (likely(!fn_str->is_wide_char && !fn_str->is_slice
                       && bt_is_clean_ascii(fn_str->u.str8, fn_str->len))) {
            bt_put(ctx, &b, (const char*)fn_str->u.str8, fn_str->len);
        } else {
            const char* cstr = JS_ToCString(ctx, JS_MKPTR(JS_TAG_STRING, fn_str));
            if (!cstr) {
                js_drop_catchable_exception(ctx);
                bt_put(ctx, &b, "<anonymous>", 11);
            } else if (cstr[0] == '\0') {
                bt_put(ctx, &b, "<anonymous>", 11);
            } else {
                bt_put_cstr(ctx, &b, cstr);
            }
            JS_FreeCString(ctx, cstr);
        }

        p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (js_class_has_bytecode(p->class_id)) {
            JSFunctionBytecode* bc;
            int line_num1, col_num1;

            bc = p->u.func.function_bytecode;
            if (bc->has_debug) {
                JSAtom fa = bc->debug.filename;
                line_num1 = find_line_num(ctx, bc,
                    (uint32_t)(sf->cur_pc - bc->byte_code_buf - 1), &col_num1);
                bt_put(ctx, &b, " (", 2);
                if (likely(!__JS_AtomIsTaggedInt(fa))) {
                    JSAtomStruct* fs = ctx->rt->atom_array[fa];
                    if (likely(fs->atom_type == JS_ATOM_TYPE_STRING && !fs->is_wide_char && !fs->is_slice
                            && bt_is_clean_ascii(fs->u.str8, fs->len))) {
                        bt_put(ctx, &b, (const char*)fs->u.str8, fs->len);
                        goto bt_fname_done;
                    }
                }
                {
                    const char* atom_str = JS_AtomToCString(ctx, fa);
                    if (!atom_str) {
                        js_drop_catchable_exception(ctx);
                        bt_buf_free(ctx, &b);
                        return;
                    }
                    bt_put_cstr(ctx, &b, atom_str);
                    JS_FreeCString(ctx, atom_str);
                }
            bt_fname_done:
                if (line_num1 != 0) {
                    bt_putc(ctx, &b, ':');
                    bt_put_int(ctx, &b, line_num1);
                    bt_putc(ctx, &b, ':');
                    bt_put_int(ctx, &b, col_num1);
                }
                bt_putc(ctx, &b, ')');
            }
        } else {
            bt_put(ctx, &b, " (native)", 9);
        }
        bt_putc(ctx, &b, '\n');
    }
    if (b.err) {
        str = JS_NULL;
    } else if (likely(b.ascii)) {
        str = js_new_string8_len(ctx, b.buf, (int)b.len);
        if (JS_IsException(str)) {
            js_drop_catchable_exception(ctx);
            str = JS_NULL;
        }
    } else {
        bt_putc(ctx, &b, '\0');
        if (b.err) {
            str = JS_NULL;
        } else {
            str = JS_NewStringWtf8(ctx, b.buf);
            if (JS_IsException(str)) {
                js_drop_catchable_exception(ctx);
                str = JS_NULL;
            }
        }
    }
    bt_buf_free(ctx, &b);
    JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_stack, str,
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
}

void build_backtrace(JSContext* ctx, JSValueConst error_obj,
    const char* filename, int line_num, int col_num,
    int backtrace_flags)
{
    JSRuntime* rt = ctx->rt;
    JSValue held, saved_exc = JS_UNINITIALIZED;
    BOOL has_saved = FALSE, saved_uncatch = FALSE;
    if (!JS_IsObject(error_obj))
        return;
    held = JS_DupValue(ctx, error_obj);
    if (!JS_IsUninitialized(rt->current_exception)) {
        saved_exc = rt->current_exception;
        saved_uncatch = rt->current_exception_is_uncatchable;
        rt->current_exception = JS_UNINITIALIZED;
        rt->current_exception_is_uncatchable = FALSE;
        has_saved = TRUE;
    }
    build_backtrace_held(ctx, held, filename, line_num, col_num, backtrace_flags);
    if (has_saved) {
        if (rt->current_exception_is_uncatchable) {
            JS_FreeValueRT(rt, saved_exc);
        } else {
            js_drop_catchable_exception(ctx);
            rt->current_exception = saved_exc;
            rt->current_exception_is_uncatchable = saved_uncatch;
        }
    }
    JS_FreeValue(ctx, held);
}

static BOOL is_backtrace_needed(JSContext* ctx, JSValueConst obj)
{
    JSObject* p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_ERROR)
        return FALSE;
    if (find_own_property1(p, JS_ATOM_stack))
        return FALSE;
    return TRUE;
}

JSValue JS_NewError(JSContext* ctx)
{
    return JS_NewObjectClass(ctx, JS_CLASS_ERROR);
}

JSValue JS_NewStringVF(JSContext* ctx, const char* fmt, va_list ap)
{
    char buf[256];
    char* p = buf;
    va_list aq;
    size_t len;
    int n;
    JSValue s;

    va_copy(aq, ap);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    len = n < 0 ? 0 : (size_t)n;
    if (len >= sizeof(buf)) {
        p = js_malloc_rt(ctx->rt, len + 1);
        if (p && vsnprintf(p, len + 1, fmt, aq) != n) {
            js_free_rt(ctx->rt, p);
            p = NULL;
        }
        if (!p) {
            p = buf;
            len = sizeof(buf) - 1;
        }
    }
    va_end(aq);
    s = JS_NewStringLenWtf8(ctx, p, len);
    if (p != buf)
        js_free_rt(ctx->rt, p);
    return s;
}

JSValue JS_ThrowError2(JSContext* ctx, JSErrorEnum error_num,
    const char* fmt, va_list ap, BOOL add_backtrace)
{
    JSValue obj, ret, msg;

    msg = JS_NewStringVF(ctx, fmt, ap);
    obj = JS_NewObjectProtoClass(ctx, ctx->native_error_proto[error_num],
        JS_CLASS_ERROR);
    if (unlikely(JS_IsException(obj))) {
        JS_FreeValue(ctx, msg);
        obj = JS_IsObject(ctx->oom_error) ? JS_DupValue(ctx, ctx->oom_error) : JS_NULL;
    } else {
        JS_DefinePropertyValue(ctx, obj, JS_ATOM_message,
            JS_IsException(msg) ? JS_AtomToString(ctx, JS_ATOM_empty_string) : msg,
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        if (add_backtrace) {
            build_backtrace(ctx, obj, NULL, 0, 0, 0);
        }
    }
    ret = JS_Throw(ctx, obj);
    return ret;
}

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowSyntaxError(JSContext* ctx, const char* fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_SYNTAX_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowTypeError(JSContext* ctx, const char* fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_TYPE_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

int __attribute__((format(printf, 3, 4))) JS_ThrowTypeErrorOrFalse(JSContext* ctx, int flags, const char* fmt, ...)
{
    va_list ap;

    if ((flags & JS_PROP_THROW) || ((flags & JS_PROP_THROW_STRICT) && is_strict_mode(ctx))) {
        va_start(ap, fmt);
        JS_ThrowError(ctx, JS_TYPE_ERROR, fmt, ap);
        va_end(ap);
        return -1;
    } else {
        return FALSE;
    }
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
JSValue __attribute__((format(printf, 3, 4))) __JS_ThrowSyntaxErrorAtom(JSContext* ctx, JSAtom atom, const char* fmt, ...)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    return JS_ThrowSyntaxError(ctx, fmt,
        JS_AtomGetStr(ctx, buf, sizeof(buf), atom));
}
#pragma GCC diagnostic pop

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowReferenceError(JSContext* ctx, const char* fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_REFERENCE_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

JSValue JS_ThrowTypeErrorV(JSContext* ctx, const char* fmt, va_list ap)
{
    return JS_ThrowError(ctx, JS_TYPE_ERROR, fmt, ap);
}

JSValue JS_ThrowRangeErrorV(JSContext* ctx, const char* fmt, va_list ap)
{
    return JS_ThrowError(ctx, JS_RANGE_ERROR, fmt, ap);
}

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowRangeError(JSContext* ctx, const char* fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_RANGE_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowInternalError(JSContext* ctx, const char* fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_INTERNAL_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

JSValue JS_ThrowOutOfMemory(JSContext* ctx)
{
    JSRuntime* rt = ctx->rt;
    if (!rt->in_out_of_memory) {
        rt->in_out_of_memory = TRUE;
        JS_ThrowInternalError(ctx, "out of memory");
        rt->in_out_of_memory = FALSE;
    }
    return JS_EXCEPTION;
}

uint32_t JS_GetStackOverflows(JSRuntime* rt)
{
    return rt->stack_overflows;
}

JSValue JS_ThrowStackOverflow(JSContext* ctx)
{
    ctx->rt->stack_overflows++;
    return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");
}

JSValue JS_ThrowTypeErrorNotAnObject(JSContext* ctx)
{
    return JS_ThrowTypeError(ctx, "not an object");
}

JSValue JS_ThrowTypeErrorNotAConstructor(JSContext* ctx,
    JSValueConst func_obj)
{
    const char* name;
    if (!JS_IsFunction(ctx, func_obj))
        goto fail;
    name = get_prop_string(ctx, func_obj, JS_ATOM_name);
    if (!name) {
    fail:
        return JS_ThrowTypeError(ctx, "not a constructor");
    }
    JS_ThrowTypeError(ctx, "%s is not a constructor", name);
    JS_FreeCString(ctx, name);
    return JS_EXCEPTION;
}

static JSValue JS_ThrowTypeErrorNotASymbol(JSContext* ctx)
{
    return JS_ThrowTypeError(ctx, "not a symbol");
}

static JSValue JS_ThrowReferenceErrorNotDefined(JSContext* ctx, JSAtom name)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    return JS_ThrowReferenceError(ctx, "'%s' is not defined",
        JS_AtomGetStr(ctx, buf, sizeof(buf), name));
}

static JSValue JS_ThrowReferenceErrorUninitialized(JSContext* ctx, JSAtom name)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    return JS_ThrowReferenceError(ctx, "%s is not initialized",
        name == JS_ATOM_NULL ? "lexical variable" : JS_AtomGetStr(ctx, buf, sizeof(buf), name));
}

static JSValue JS_ThrowReferenceErrorUninitialized2(JSContext* ctx,
    JSFunctionBytecode* b,
    int idx, BOOL is_ref)
{
    JSAtom atom = JS_ATOM_NULL;
    if (is_ref) {
        atom = b->closure_var[idx].var_name;
    } else {
        if (b->vardefs)
            atom = b->vardefs[b->arg_count + idx].var_name;
    }
    return JS_ThrowReferenceErrorUninitialized(ctx, atom);
}

static no_inline __exception int __js_poll_interrupts(JSContext* ctx)
{
    JSRuntime* rt = ctx->rt;
    ctx->interrupt_counter = JS_INTERRUPT_COUNTER_INIT;
    if (rt->interrupt_handler) {
        if (rt->interrupt_handler(rt, rt->interrupt_opaque)) {
            JS_ThrowInterrupted(ctx);
            return -1;
        }
    }
    return 0;
}

__exception int js_poll_interrupts(JSContext* ctx)
{
    if (unlikely(--ctx->interrupt_counter <= 0)) {
        return __js_poll_interrupts(ctx);
    } else {
        return 0;
    }
}

int JS_CheckInterrupt(JSContext* ctx)
{
    return __js_poll_interrupts(ctx);
}

int JS_SetPrototypeInternal(JSContext* ctx, JSValueConst obj,
    JSValueConst proto_val,
    BOOL throw_flag)
{
    JSObject *proto, *p;
    JSShape* sh;

    if (throw_flag) {
        if (JS_VALUE_GET_TAG(obj) == JS_TAG_NULL || JS_VALUE_GET_TAG(obj) == JS_TAG_UNDEFINED)
            goto not_obj;
    } else {
        if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
            goto not_obj;
    }
    p = JS_VALUE_GET_OBJ(obj);
    if (JS_VALUE_GET_TAG(proto_val) != JS_TAG_OBJECT) {
        if (JS_VALUE_GET_TAG(proto_val) != JS_TAG_NULL) {
        not_obj:
            JS_ThrowTypeErrorNotAnObject(ctx);
            return -1;
        }
        proto = NULL;
    } else {
        proto = JS_VALUE_GET_OBJ(proto_val);
    }

    if (throw_flag && JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return TRUE;

    if (unlikely(p->is_exotic)) {
        const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
        int ret;
        if (em && em->set_prototype) {
            ret = em->set_prototype(ctx, obj, proto_val);
            if (ret == 0 && throw_flag) {
                JS_ThrowTypeError(ctx, "proxy: bad prototype");
                return -1;
            } else {
                return ret;
            }
        }
    }

    sh = p->shape;
    if (sh->proto == proto)
        return TRUE;
    if (unlikely(p->has_immutable_prototype)) {
        if (throw_flag) {
            JS_ThrowTypeError(ctx, "prototype is immutable");
            return -1;
        } else {
            return FALSE;
        }
    }
    if (unlikely(!p->extensible)) {
        if (throw_flag) {
            JS_ThrowTypeError(ctx, "object is not extensible");
            return -1;
        } else {
            return FALSE;
        }
    }
    if (proto) {
        JSObject* q = proto;
        uint32_t depth = 0;
        while (q) {
            if (q == p)
                goto cycle;
            if (q->class_id == JS_CLASS_PROXY)
                break;
            if (depth++ >= JS_PROTO_WALK_LIMIT)
                goto cycle;
            q = q->shape->proto;
        }
        JS_DupValue(ctx, proto_val);
    }

    if (js_shape_prepare_update(ctx, p, NULL)) {
        if (proto)
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, proto));
        return -1;
    }
    sh = p->shape;
    if (sh->proto)
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, sh->proto));
    sh->proto = proto;
    p->is_std_array_prototype = FALSE;
    return TRUE;
cycle:
    if (throw_flag) {
        JS_ThrowTypeError(ctx, "circular prototype chain");
        return -1;
    } else {
        return FALSE;
    }
}

int JS_SetPrototype(JSContext* ctx, JSValueConst obj, JSValueConst proto_val)
{
    return JS_SetPrototypeInternal(ctx, obj, proto_val, TRUE);
}

static JSValueConst JS_GetPrototypePrimitive(JSContext* ctx, JSValueConst val)
{
    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        val = ctx->class_proto[JS_CLASS_STRING];
        break;
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
        val = ctx->class_proto[JS_CLASS_NUMBER];
        break;
    case JS_TAG_BOOL:
        val = ctx->class_proto[JS_CLASS_BOOLEAN];
        break;
    case JS_TAG_SYMBOL:
        val = ctx->class_proto[JS_CLASS_SYMBOL];
        break;
    case JS_TAG_SHORT_BIG_INT:
    case JS_TAG_BIG_INT:
        val = ctx->class_proto[JS_CLASS_BIG_INT];
        break;
    case JS_TAG_OBJECT:
    case JS_TAG_NULL:
    case JS_TAG_UNDEFINED:
    default:
        val = JS_NULL;
        break;
    }
    return val;
}

JSValue JS_GetPrototype(JSContext* ctx, JSValueConst obj)
{
    JSValue val;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        JSObject* p;
        p = JS_VALUE_GET_OBJ(obj);
        if (unlikely(p->is_exotic)) {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->get_prototype) {
                return em->get_prototype(ctx, obj);
            }
        }
        p = p->shape->proto;
        if (!p)
            val = JS_NULL;
        else
            val = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
    } else {
        val = JS_DupValue(ctx, JS_GetPrototypePrimitive(ctx, obj));
    }
    return val;
}

JSValue JS_GetPrototypeFree(JSContext* ctx, JSValue obj)
{
    JSValue obj1;
    obj1 = JS_GetPrototype(ctx, obj);
    JS_FreeValue(ctx, obj);
    return obj1;
}

int JS_OrdinaryIsInstanceOf(JSContext* ctx, JSValueConst val,
    JSValueConst obj)
{
    JSValue obj_proto;
    JSObject* proto;
    const JSObject *p, *proto1;
    BOOL ret;

    if (!JS_IsFunction(ctx, obj))
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id == JS_CLASS_BOUND_FUNCTION) {
        JSBoundFunction* s = p->u.bound_function;
        return JS_IsInstanceOf(ctx, val, s->func_obj);
    }

    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return FALSE;
    obj_proto = JS_GetProperty(ctx, obj, JS_ATOM_prototype);
    if (JS_VALUE_GET_TAG(obj_proto) != JS_TAG_OBJECT) {
        if (!JS_IsException(obj_proto))
            JS_ThrowTypeError(ctx, "operand 'prototype' property is not an object");
        ret = -1;
        goto done;
    }
    proto = JS_VALUE_GET_OBJ(obj_proto);
    p = JS_VALUE_GET_OBJ(val);
    for (;;) {
        proto1 = p->shape->proto;
        if (!proto1) {
            if (unlikely(p->is_exotic && !p->fast_array)) {
                JSValue obj1;
                obj1 = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, DYN_UNCONST(p)));
                for (;;) {
                    obj1 = JS_GetPrototypeFree(ctx, obj1);
                    if (JS_IsException(obj1)) {
                        ret = -1;
                        break;
                    }
                    if (JS_IsNull(obj1)) {
                        ret = FALSE;
                        break;
                    }
                    if (proto == JS_VALUE_GET_OBJ(obj1)) {
                        JS_FreeValue(ctx, obj1);
                        ret = TRUE;
                        break;
                    }
                    if (js_poll_interrupts(ctx)) {
                        JS_FreeValue(ctx, obj1);
                        ret = -1;
                        break;
                    }
                }
            } else {
                ret = FALSE;
            }
            break;
        }
        p = proto1;
        if (proto == p) {
            ret = TRUE;
            break;
        }
    }
done:
    JS_FreeValue(ctx, obj_proto);
    return ret;
}

int JS_IsInstanceOf(JSContext* ctx, JSValueConst val, JSValueConst obj)
{
    JSValue method;

    if (!JS_IsObject(obj))
        goto fail;
    method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_hasInstance);
    if (JS_IsException(method))
        return -1;
    if (!JS_IsNull(method) && !JS_IsUndefined(method)) {
        JSValue ret;
        ret = JS_CallFree(ctx, method, obj, 1, &val);
        return JS_ToBoolFree(ctx, ret);
    }

    if (!JS_IsFunction(ctx, obj)) {
    fail:
        JS_ThrowTypeError(ctx, "invalid 'instanceof' right operand");
        return -1;
    }
    return JS_OrdinaryIsInstanceOf(ctx, val, obj);
}

JSAutoInitFunc* const js_autoinit_func_table[] = {
    js_instantiate_prototype,
    js_module_ns_autoinit,
    JS_InstantiateFunctionListItem2,
};

static int JS_AutoInitProperty(JSContext* ctx, JSObject* p, JSAtom prop,
    JSProperty* pr, JSShapeProperty* prs)
{
    JSValue val;
    JSContext* realm;
    JSAutoInitFunc* func;
    JSAutoInitIDEnum id;

    if (js_shape_prepare_update(ctx, p, &prs))
        return -1;

    realm = js_autoinit_get_realm(pr);
    id = js_autoinit_get_id(pr);
    if (unlikely((unsigned)id >= countof(js_autoinit_func_table))) {
        JS_ThrowInternalError(ctx, "invalid autoinit id");
        return -1;
    }
    func = js_autoinit_func_table[id];
    val = func(realm, p, prop, pr->u.init.opaque);
    if (JS_IsException(val))
        return -1;
    if (id == JS_AUTOINIT_ID_MODULE_NS && JS_VALUE_GET_TAG(val) == JS_TAG_STRING) {
        js_autoinit_free(ctx->rt, pr);
        prs->flags &= ~JS_PROP_TMASK;
        prs->flags |= JS_PROP_VARREF;
        pr->u.var_ref = JS_VALUE_GET_PTR(val);
        js_rc(pr->u.var_ref)->ref_count++;
    } else if (p->class_id == JS_CLASS_GLOBAL_OBJECT) {
        JSVarRef* var_ref;
        var_ref = js_create_var_ref(ctx, FALSE);
        if (!var_ref) {
            JS_FreeValue(ctx, val);
            return -1;
        }
        js_autoinit_free(ctx->rt, pr);
        prs->flags &= ~JS_PROP_TMASK;
        prs->flags |= JS_PROP_VARREF;
        pr->u.var_ref = var_ref;
        var_ref->value = val;
        var_ref->is_const = !(prs->flags & JS_PROP_WRITABLE);
    } else {
        js_autoinit_free(ctx->rt, pr);
        prs->flags &= ~JS_PROP_TMASK;
        pr->u.value = val;
    }
    return 0;
}
