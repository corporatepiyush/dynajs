static int JS_WriteObjectAtoms(BCWriterState* s)
{
    JSRuntime* rt = s->ctx->rt;
    DynBuf dbuf1;
    int i, atoms_size;

    dbuf1 = s->dbuf;
    js_dbuf_init(s->ctx, &s->dbuf);
    bc_put_u8(s, BC_VERSION);

    bc_put_leb128(s, s->idx_to_atom_count);
    for (i = 0; i < s->idx_to_atom_count; i++) {
        JSAtomStruct* p = rt->atom_array[s->idx_to_atom[i]];
        JS_WriteString(s, p);
    }
    atoms_size = s->dbuf.size;
    if (dbuf_error(&s->dbuf) || dbuf_claim(&dbuf1, atoms_size))
        goto fail;
    memmove(dbuf1.buf + atoms_size, dbuf1.buf, dbuf1.size);
    memcpy(dbuf1.buf, s->dbuf.buf, atoms_size);
    dbuf1.size += atoms_size;
    dbuf_free(&s->dbuf);
    s->dbuf = dbuf1;
    return 0;
fail:
    dbuf_free(&dbuf1);
    return -1;
}

uint8_t* JS_WriteObject3(JSContext* ctx, size_t* psize, JSValueConst obj,
    int flags, uint8_t*** psab_tab, size_t* psab_tab_len, const JSValue* xfer, uint32_t nxfer)
{
    BCWriterState ss, *s = &ss;

    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->allow_bytecode = ((flags & JS_WRITE_OBJ_BYTECODE) != 0);
    s->allow_sab = ((flags & JS_WRITE_OBJ_SAB) != 0);
    s->allow_reference = ((flags & JS_WRITE_OBJ_REFERENCE) != 0);
    s->xfer = xfer;
    s->nxfer = nxfer;
    if (s->allow_bytecode)
        s->first_atom = JS_ATOM_END;
    else
        s->first_atom = 1;
    js_dbuf_init(ctx, &s->dbuf);
    js_object_list_init(&s->object_list);

    if (JS_WriteObjectRec(s, obj))
        goto fail;
    if (JS_WriteObjectAtoms(s))
        goto fail;
    js_object_list_end(ctx, &s->object_list);
    js_free(ctx, s->atom_to_idx);
    js_free(ctx, s->idx_to_atom);
    *psize = s->dbuf.size;
    if (psab_tab)
        *psab_tab = s->sab_tab;
    if (psab_tab_len)
        *psab_tab_len = s->sab_tab_len;
    return s->dbuf.buf;
fail:
    if (!JS_HasException(ctx))
        JS_ThrowOutOfMemory(ctx);
    js_object_list_end(ctx, &s->object_list);
    js_free(ctx, s->atom_to_idx);
    js_free(ctx, s->idx_to_atom);
    js_free(ctx, s->sab_tab);
    dbuf_free(&s->dbuf);
    *psize = 0;
    if (psab_tab)
        *psab_tab = NULL;
    if (psab_tab_len)
        *psab_tab_len = 0;
    return NULL;
}

uint8_t* JS_WriteObject2(JSContext* ctx, size_t* psize, JSValueConst obj,
    int flags, uint8_t*** psab_tab, size_t* psab_tab_len)
{
    return JS_WriteObject3(ctx, psize, obj, flags, psab_tab, psab_tab_len, NULL, 0);
}

uint8_t* JS_WriteObject(JSContext* ctx, size_t* psize, JSValueConst obj,
    int flags)
{
    return JS_WriteObject2(ctx, psize, obj, flags, NULL, NULL);
}

typedef struct BCReaderState {
    JSContext* ctx;
    const uint8_t *buf_start, *ptr, *buf_end;
    uint32_t first_atom;
    uint32_t idx_to_atom_count;
    JSAtom* idx_to_atom;
    int error_state;
    BOOL allow_sab : 8;
    BOOL allow_bytecode : 8;
    BOOL is_rom_data : 8;
    BOOL allow_reference : 8;
    JSValue (*xfer_fn)(JSContext* ctx, void* opaque, uint32_t idx);
    void* xfer_opaque;
    JSObject** objects;
    int objects_count;
    int objects_size;

#ifdef DUMP_READ_OBJECT
    const uint8_t* ptr_last;
    int level;
#endif
} BCReaderState;

#ifdef DUMP_READ_OBJECT
static void __attribute__((format(printf, 2, 3))) bc_read_trace(BCReaderState* s, const char* fmt, ...)
{
    va_list ap;
    int i, n, n0;

    if (!s->ptr_last)
        s->ptr_last = s->buf_start;

    n = n0 = 0;
    if (s->ptr > s->ptr_last || s->ptr == s->buf_start) {
        n0 = printf("%04x: ", (int)(s->ptr_last - s->buf_start));
        n += n0;
    }
    for (i = 0; s->ptr_last < s->ptr; i++) {
        if ((i & 7) == 0 && i > 0) {
            printf("\n%*s", n0, "");
            n = n0;
        }
        n += printf(" %02x", *s->ptr_last++);
    }
    if (*fmt == '}')
        s->level--;
    if (n < 32 + s->level * 2) {
        printf("%*s", 32 + s->level * 2 - n, "");
    }
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    if (strchr(fmt, '{'))
        s->level++;
}
#else
#define bc_read_trace(...)
#endif

static int bc_read_error_end(BCReaderState* s)
{
    if (!s->error_state) {
        JS_ThrowSyntaxError(s->ctx, "read after the end of the buffer");
    }
    return s->error_state = -1;
}

static int bc_get_u8(BCReaderState* s, uint8_t* pval)
{
    if (unlikely(s->buf_end - s->ptr < 1)) {
        *pval = 0;
        return bc_read_error_end(s);
    }
    *pval = *s->ptr++;
    return 0;
}

static int bc_get_u16(BCReaderState* s, uint16_t* pval)
{
    uint16_t v;
    if (unlikely(s->buf_end - s->ptr < 2)) {
        *pval = 0;
        return bc_read_error_end(s);
    }
    v = get_u16(s->ptr);
    if (is_be())
        v = bswap16(v);
    *pval = v;
    s->ptr += 2;
    return 0;
}

static __maybe_unused int bc_get_u32(BCReaderState* s, uint32_t* pval)
{
    uint32_t v;
    if (unlikely(s->buf_end - s->ptr < 4)) {
        *pval = 0;
        return bc_read_error_end(s);
    }
    v = get_u32(s->ptr);
    if (is_be())
        v = bswap32(v);
    *pval = v;
    s->ptr += 4;
    return 0;
}

static int bc_get_u64(BCReaderState* s, uint64_t* pval)
{
    uint64_t v;
    if (unlikely(s->buf_end - s->ptr < 8)) {
        *pval = 0;
        return bc_read_error_end(s);
    }
    v = get_u64(s->ptr);
    if (is_be())
        v = bswap64(v);
    *pval = v;
    s->ptr += 8;
    return 0;
}

static int bc_get_leb128(BCReaderState* s, uint32_t* pval)
{
    int ret;
    ret = get_leb128(pval, s->ptr, s->buf_end);
    if (unlikely(ret < 0))
        return bc_read_error_end(s);
    s->ptr += ret;
    return 0;
}

static int bc_get_sleb128(BCReaderState* s, int32_t* pval)
{
    int ret;
    ret = get_sleb128(pval, s->ptr, s->buf_end);
    if (unlikely(ret < 0))
        return bc_read_error_end(s);
    s->ptr += ret;
    return 0;
}

static int bc_get_leb128_int(BCReaderState* s, int* pval)
{
    return bc_get_leb128(s, (uint32_t*)pval);
}

static int bc_get_leb128_u16(BCReaderState* s, uint16_t* pval)
{
    uint32_t val;
    if (bc_get_leb128(s, &val)) {
        *pval = 0;
        return -1;
    }
    if (val > 0xffff) {
        *pval = 0;
        return bc_read_error_end(s);
    }
    *pval = val;
    return 0;
}

static int bc_get_buf(BCReaderState* s, uint8_t* buf, uint32_t buf_len)
{
    if (buf_len != 0) {
        if (unlikely(!buf || s->buf_end - s->ptr < buf_len))
            return bc_read_error_end(s);
        memcpy(buf, s->ptr, buf_len);
        s->ptr += buf_len;
    }
    return 0;
}

static int bc_idx_to_atom(BCReaderState* s, JSAtom* patom, uint32_t idx)
{
    JSAtom atom;

    if (__JS_AtomIsTaggedInt(idx)) {
        atom = idx;
    } else if (idx < s->first_atom) {
        atom = JS_DupAtom(s->ctx, idx);
    } else {
        idx -= s->first_atom;
        if (idx >= s->idx_to_atom_count) {
            JS_ThrowSyntaxError(s->ctx, "invalid atom index (pos=%u)",
                (unsigned int)(s->ptr - s->buf_start));
            *patom = JS_ATOM_NULL;
            return s->error_state = -1;
        }
        atom = JS_DupAtom(s->ctx, s->idx_to_atom[idx]);
    }
    *patom = atom;
    return 0;
}

static int bc_get_atom(BCReaderState* s, JSAtom* patom)
{
    uint32_t v;
    if (bc_get_leb128(s, &v))
        return -1;
    if (v & 1) {
        *patom = __JS_AtomFromUInt32(v >> 1);
        return 0;
    } else {
        return bc_idx_to_atom(s, patom, v >> 1);
    }
}

static JSString* JS_ReadString(BCReaderState* s)
{
    uint32_t len;
    size_t size;
    BOOL is_wide_char;
    JSString* p;

    if (bc_get_leb128(s, &len))
        return NULL;
    is_wide_char = len & 1;
    len >>= 1;
    if (len > JS_STRING_LEN_MAX) {
        JS_ThrowInternalError(s->ctx, "string too long");
        return NULL;
    }
    size = (size_t)len << is_wide_char;
    if ((size_t)(s->buf_end - s->ptr) < size) {
        bc_read_error_end(s);
        return NULL;
    }
    p = js_alloc_string(s->ctx, len, is_wide_char);
    if (!p) {
        s->error_state = -1;
        return NULL;
    }
    memcpy(p->u.str8, s->ptr, size);
    s->ptr += size;
    if (is_wide_char) {
        if (is_be()) {
            uint32_t i;
            for (i = 0; i < len; i++)
                p->u.str16[i] = bswap16(p->u.str16[i]);
        }
    } else {
        p->u.str8[size] = '\0';
    }
#ifdef DUMP_READ_OBJECT
    JS_DumpString(s->ctx->rt, p);
    printf("\n");
#endif
    return p;
}

static uint32_t bc_get_flags(uint32_t flags, int* pidx, int n)
{
    uint32_t val;
    val = (flags >> *pidx) & ((1U << n) - 1);
    *pidx += n;
    return val;
}

#if SHORT_OPCODES
_Static_assert(OP_set_loc3 - OP_get_loc0 == 11 && OP_put_arg3 - OP_get_arg0 == 7 && OP_put_var_ref3 - OP_get_var_ref0 == 7,
    "implicit-index opcodes are consecutive groups of four");
#endif

static BOOL bc_var_captured(const JSFunctionBytecode* b, uint32_t slot)
{
    return b->vardefs[slot].is_captured;
}

static BOOL bc_eval_scope_ok(const JSFunctionBytecode* b, uint32_t operand)
{
    int i, steps = 0;

    if (operand >= (uint32_t)b->var_count + 2)
        return FALSE;
    for (i = (int)operand + ARG_SCOPE_END; i >= 0; i = b->vardefs[b->arg_count + i].scope_next) {
        if (++steps > b->var_count)
            return FALSE;
    }
    return TRUE;
}

static BOOL bc_using_dispose_flags_ok(uint32_t flags)
{
    switch (flags) {
    case USING_DISPOSE_ALL << 2:
    case (USING_DISPOSE_ALL << 2) | 2:
    case USING_DISPOSE_BEGIN << 2:
    case (USING_DISPOSE_BEGIN << 2) | 2:
    case USING_DISPOSE_STEP << 2:
    case USING_DISPOSE_TAKE << 2:
    case (USING_DISPOSE_REJECT << 2) | 2:
    case USING_DISPOSE_FINISH << 2:
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL bc_operands_ok(const JSFunctionBytecode* b, const uint8_t* bc,
    int pos, int op)
{
    uint32_t vars = b->var_count, args = b->arg_count;
    uint32_t cvs = (uint32_t)b->closure_var_count;
    uint32_t cps = (uint32_t)b->cpool_count;
    uint32_t idx;

    if (op == OP_ext) {
        int op2 = bc[pos + 1];
        switch (opcode_info2[op2].fmt) {
        case OP_FMT_loc2:
            if (op2 == OP2_using_add)
                return get_u16(bc + pos + 2) <= 2 && get_u16(bc + pos + 4) == 0;
            if (op2 == OP2_using_dispose)
                return bc_using_dispose_flags_ok(get_u16(bc + pos + 2)) && get_u16(bc + pos + 4) == 0;
            return get_u16(bc + pos + 2) < vars && get_u16(bc + pos + 4) < vars;
        case OP_FMT_var_ref:
            return get_u16(bc + pos + 2) < cvs;
        case OP_FMT_label_const8:
            return bc[pos + 6] < cps;
        case OP_FMT_label_var_ref_atom:
            return get_u16(bc + pos + 6) < cvs;
        case OP_FMT_label_loc2:
            return get_u16(bc + pos + 6) < vars && get_u16(bc + pos + 8) < vars;
        case OP_FMT_label_loc_arg:
            return get_u16(bc + pos + 6) < vars && get_u16(bc + pos + 8) < args;
        case OP_FMT_label_loc_i32:
            return get_u16(bc + pos + 6) < vars;
        case OP_FMT_atom_loc:
            if (bc[pos + 6] > 3)
                return FALSE;
            idx = get_u16(bc + pos + 7);
            if (bc[pos + 6] == 2)
                return idx < args;
            return bc[pos + 6] == 3 || idx < vars;
        case OP_FMT_atom_i8:
            return bc[pos + 6] <= 1 && (bc[pos + 6] == 0 || bc[pos + 7] < cps);
        case OP_FMT_atom_const:
            return get_u32(bc + pos + 6) < cps;
        default:
            return TRUE;
        }
    }
    switch (short_opcode_info(op).fmt) {
    case OP_FMT_const:
        return get_u32(bc + pos + 1) < cps;
    case OP_FMT_const8:
        return bc[pos + 1] < cps;
    case OP_FMT_loc:
        idx = get_u16(bc + pos + 1);
        return idx < vars && (op != OP_close_loc || bc_var_captured(b, args + idx));
    case OP_FMT_loc8:
        return bc[pos + 1] < vars;
    case OP_FMT_arg:
        return get_u16(bc + pos + 1) < args;
    case OP_FMT_var_ref:
        return get_u16(bc + pos + 1) < cvs;
#if SHORT_OPCODES
    case OP_FMT_none_loc:
        return (uint32_t)((op - OP_get_loc0) & 3) < vars;
    case OP_FMT_none_arg:
        return (uint32_t)((op - OP_get_arg0) & 3) < args;
    case OP_FMT_none_var_ref:
        return (uint32_t)((op - OP_get_var_ref0) & 3) < cvs;
#endif
    case OP_FMT_atom_u16:
        idx = get_u16(bc + pos + 5);
        switch (op) {
        case OP_make_loc_ref:
            return idx < vars && bc_var_captured(b, args + idx);
        case OP_make_arg_ref:
            return idx < args && bc_var_captured(b, idx);
        case OP_make_var_ref_ref:
            return idx < cvs;
#if SHORT_OPCODES
        case OP_get_loc_field:
            return idx < vars;
        case OP_get_arg_field:
            return idx < args;
#endif
        default:
            return FALSE;
        }
    case OP_FMT_label_u16:
        return get_u16(bc + pos + 5) < vars;
    case OP_FMT_label_loc_i32:
        return get_u16(bc + pos + 5) < vars;
    case OP_FMT_loc2:
        return get_u16(bc + pos + 1) < vars && get_u16(bc + pos + 3) < vars;
    case OP_FMT_u8:
        return op != OP_special_object || bc[pos + 1] <= OP_SPECIAL_OBJECT_IMPORT_META;
    case OP_FMT_npop_u16:
        return bc_eval_scope_ok(b, get_u16(bc + pos + 3));
    case OP_FMT_u16:
        return op != OP_apply_eval || bc_eval_scope_ok(b, get_u16(bc + pos + 1));
    default:
        return TRUE;
    }
}

static int JS_ReadFunctionBytecode(BCReaderState* s, JSFunctionBytecode* b,
    int byte_code_offset, uint32_t bc_len)
{
    uint8_t* bc_buf;
    int pos, len, op;
    JSAtom atom;
    uint32_t idx;

    if (s->is_rom_data) {
        if (unlikely(s->buf_end - s->ptr < bc_len))
            return bc_read_error_end(s);
        bc_buf = DYN_UNCONST(s->ptr);
        s->ptr += bc_len;
    } else {
        bc_buf = (void*)((uint8_t*)b + byte_code_offset);
        if (bc_get_buf(s, bc_buf, bc_len))
            return -1;
    }
    b->byte_code_buf = bc_buf;

    if (is_be())
        bc_byte_swap(bc_buf, bc_len);

    pos = 0;
    while (pos < bc_len) {
        op = bc_buf[pos];
        if (op >= OP_COUNT) {
            b->byte_code_len = pos;
            return bc_read_error_end(s);
        }
        if (op == OP_ext) {
            int op2;
            if ((uint32_t)2 > bc_len - (uint32_t)pos) {
                b->byte_code_len = pos;
                return bc_read_error_end(s);
            }
            op2 = bc_buf[pos + 1];
            if (op2 >= OP2_COUNT) {
                b->byte_code_len = pos;
                return bc_read_error_end(s);
            }
            len = opcode_info2[op2].size;
            if ((uint32_t)len > bc_len - (uint32_t)pos) {
                b->byte_code_len = pos;
                return bc_read_error_end(s);
            }
            if (!bc_operands_ok(b, bc_buf, pos, op))
                goto invalid_operand;
            if (opcode_info2[op2].fmt == OP_FMT_label_var_ref_atom) {
                idx = get_u32(bc_buf + pos + 8);
                if (bc_idx_to_atom(s, &atom, idx)) {
                    b->byte_code_len = pos;
                    return -1;
                }
                if (!s->is_rom_data)
                    put_u32(bc_buf + pos + 8, atom);
            } else if (opcode_info2[op2].fmt == OP_FMT_atom || opcode_info2[op2].fmt == OP_FMT_atom_loc || opcode_info2[op2].fmt == OP_FMT_atom_i8 || opcode_info2[op2].fmt == OP_FMT_atom_const) {
                if (bc_idx_to_atom(s, &atom, get_u32(bc_buf + pos + 2))) {
                    b->byte_code_len = pos;
                    return -1;
                }
                if (!s->is_rom_data)
                    put_u32(bc_buf + pos + 2, atom);
            }
            pos += len;
            continue;
        }
        len = short_opcode_info(op).size;
        if ((uint32_t)len > bc_len - (uint32_t)pos) {
            b->byte_code_len = pos;
            return bc_read_error_end(s);
        }
        if (!bc_operands_ok(b, bc_buf, pos, op))
            goto invalid_operand;
        switch (short_opcode_info(op).fmt) {
        case OP_FMT_atom:
        case OP_FMT_atom_u8:
        case OP_FMT_atom_u16:
        case OP_FMT_atom_label_u8:
        case OP_FMT_atom_label_u16:
            idx = get_u32(bc_buf + pos + 1);
            if (bc_idx_to_atom(s, &atom, idx)) {
                b->byte_code_len = pos;
                return -1;
            }
            if (!s->is_rom_data) {
                put_u32(bc_buf + pos + 1, atom);
#ifdef DUMP_READ_OBJECT
                bc_read_trace(s, "at %d, fixup atom: ", pos + 1);
                print_atom(s->ctx, atom);
                printf("\n");
#endif
            }
            break;
        default:
            break;
        }
        pos += len;
    }
    return 0;

invalid_operand:
    b->byte_code_len = pos;
    JS_ThrowSyntaxError(s->ctx, "invalid bytecode operand (pos=%u)",
        (unsigned int)pos);
    return s->error_state = -1;
}

static int JS_ValidateFunctionStackSize(BCReaderState* s, JSFunctionBytecode* b);

static int JS_ValidateChildClosureVars(BCReaderState* s, JSFunctionBytecode* b)
{
    int i, j;

    for (i = 0; i < b->cpool_count; i++) {
        JSFunctionBytecode* fb;
        if (JS_VALUE_GET_TAG(b->cpool[i]) != JS_TAG_FUNCTION_BYTECODE)
            continue;
        fb = JS_VALUE_GET_PTR(b->cpool[i]);
        for (j = 0; j < fb->closure_var_count; j++) {
            JSClosureVar* cv = &fb->closure_var[j];
            switch (cv->closure_type) {
            case JS_CLOSURE_LOCAL:
                if (cv->var_idx >= b->var_count || !b->vardefs[b->arg_count + cv->var_idx].is_captured)
                    goto invalid;
                break;
            case JS_CLOSURE_ARG:
                if (cv->var_idx >= b->arg_count || !b->vardefs[cv->var_idx].is_captured)
                    goto invalid;
                break;
            case JS_CLOSURE_REF:
            case JS_CLOSURE_GLOBAL_REF:
                if (cv->var_idx >= b->closure_var_count)
                    goto invalid;
                break;
            case JS_CLOSURE_GLOBAL_DECL:
            case JS_CLOSURE_GLOBAL:
            case JS_CLOSURE_MODULE_DECL:
            case JS_CLOSURE_MODULE_IMPORT:
                break;
            }
        }
    }
    return 0;
invalid:
    JS_ThrowInternalError(s->ctx,
        "invalid function bytecode (closure var)");
    s->error_state = -1;
    return -1;
}

static BOOL bc_op_ends_flow(int op)
{
    switch (op) {
    case OP_return:
    case OP_return_undef:
    case OP_return_async:
    case OP_goto:
#if SHORT_OPCODES
    case OP_goto8:
    case OP_goto16:
    case OP_inc_loc_goto:
#endif
    case OP_throw:
    case OP_throw_error:
    case OP_ret:
    case OP_tail_call:
    case OP_tail_call_method:
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL bc_kind_op_ok(int func_kind, int op)
{
    switch (op) {
    case OP_await:
        return (func_kind & JS_FUNC_ASYNC) != 0;
    case OP_yield:
    case OP_yield_star:
    case OP_initial_yield:
        return (func_kind & JS_FUNC_GENERATOR) != 0;
    case OP_async_yield_star:
        return func_kind == JS_FUNC_ASYNC_GENERATOR;
    case OP_return_async:
        return func_kind != JS_FUNC_NORMAL;
    case OP_return:
    case OP_tail_call:
    case OP_tail_call_method:
        return func_kind == JS_FUNC_NORMAL;
    case OP_return_undef:
        return !(func_kind & JS_FUNC_GENERATOR);
    default:
        return TRUE;
    }
}

static BOOL bc_regexp_literal_ok(JSContext* ctx, JSValueConst pattern, JSValueConst code)
{
    static const char letters[] = "gimsuydxv";
    const JSString *stored, *fresh;
    JSValue flags, built;
    char str[sizeof(letters)];
    int bits, i, n = 0;
    BOOL ok;

    if (JS_VALUE_GET_TAG(pattern) != JS_TAG_STRING || JS_VALUE_GET_TAG(code) != JS_TAG_STRING)
        return FALSE;
    stored = JS_VALUE_GET_STRING(code);
    if (!ctx->compile_regexp || stored->is_wide_char || stored->len < 8)
        return FALSE;
    bits = lre_get_flags(stored->u.str8) & ~LRE_FLAG_NAMED_GROUPS;
    for (i = 0; letters[i]; i++) {
        if (bits & (1 << i))
            str[n++] = letters[i];
    }
    flags = JS_NewStringLen(ctx, str, (size_t)n);
    if (JS_IsException(flags))
        return FALSE;
    built = ctx->compile_regexp(ctx, pattern, flags);
    JS_FreeValue(ctx, flags);
    if (JS_IsException(built))
        return FALSE;
    fresh = JS_VALUE_GET_STRING(built);
    ok = !fresh->is_wide_char && fresh->len == stored->len && !memcmp(fresh->u.str8, stored->u.str8, stored->len);
    JS_FreeValue(ctx, built);
    return ok;
}

static int bc_check_regexp_sites(JSContext* ctx, const JSFunctionBytecode* b,
    const uint8_t* targets)
{
    const uint8_t* bc = b->byte_code_buf;
    uint32_t pattern = UINT32_MAX, code = UINT32_MAX;
    uint32_t cpool_count = (uint32_t)b->cpool_count;
    int pos, len, op, prev = 0;

    for (pos = 0; pos < b->byte_code_len; pos += len) {
        op = bc[pos];
        len = op == OP_ext ? opcode_info2[bc[pos + 1]].size : short_opcode_info(op).size;
        if (op == OP_regexp) {
            if ((targets[pos >> 3] & (1 << (pos & 7))) || (targets[prev >> 3] & (1 << (prev & 7)))
                || pattern >= cpool_count || code >= cpool_count
                || !bc_regexp_literal_ok(ctx, b->cpool[pattern], b->cpool[code])) {
                if (!JS_HasException(ctx))
                    JS_ThrowSyntaxError(ctx, "invalid bytecode (regexp literal, pos=%u)", (unsigned int)pos);
                return -1;
            }
        }
        prev = pos;
        pattern = code;
        code = UINT32_MAX;
        if (op == OP_push_const)
            code = get_u32(bc + pos + 1);
#if SHORT_OPCODES
        else if (op == OP_push_const8)
            code = bc[pos + 1];
#endif
    }
    return 0;
}

static int JS_ValidateFunctionBytecode(BCReaderState* s,
    JSFunctionBytecode* b, int bc_len)
{
    const uint8_t* bc = b->byte_code_buf;
    uint8_t* start_map;
    uint8_t* targets;
    size_t map_len;
    BOOL has_regexp = FALSE;
    int pos, len, op, last_op;
    int ret = -1;

    if (bc_len <= 0) {
        JS_ThrowInternalError(s->ctx, "invalid function bytecode (empty)");
        s->error_state = -1;
        return -1;
    }
    map_len = ((size_t)bc_len + 7) / 8;
    start_map = js_mallocz(s->ctx, map_len + map_len);
    if (!start_map)
        return -1;
    targets = start_map + map_len;
    pos = 0;
    last_op = -1;
    while (pos < bc_len) {
        op = bc[pos];
        if (op >= OP_COUNT)
            goto fail;
        start_map[pos >> 3] |= (uint8_t)(1 << (pos & 7));
        if (op == OP_ext) {
            if (bc_len - pos < 2 || bc[pos + 1] >= OP2_COUNT)
                goto fail;
            len = opcode_info2[bc[pos + 1]].size;
        } else {
            len = short_opcode_info(op).size;
        }
        if (len <= 0 || (uint32_t)len > (uint32_t)(bc_len - pos))
            goto fail;
        has_regexp |= op == OP_regexp;
        last_op = op;
        pos += len;
    }
    if (!bc_op_ends_flow(last_op)) {
        JS_ThrowInternalError(s->ctx,
            "invalid function bytecode (no return terminator)");
        goto fail;
    }
#define CHECK_LABEL_TARGET(operand_off, val)                                        \
    do {                                                                            \
        int64_t t = (int64_t)(operand_off) + (val);                                 \
        if (t < 0 || t >= bc_len || !(start_map[t >> 3] & (uint8_t)(1 << (t & 7)))) \
            goto fail;                                                              \
        targets[t >> 3] |= (uint8_t)(1 << (t & 7));                                  \
    } while (0)
    pos = 0;
    while (pos < bc_len) {
        op = bc[pos];
        if (op == OP_ext) {
            if (bc_len - pos < 2 || bc[pos + 1] >= OP2_COUNT)
                goto fail;
            if (opcode_info2[bc[pos + 1]].fmt == OP_FMT_label_const8
                || opcode_info2[bc[pos + 1]].fmt == OP_FMT_label_var_ref_atom
                || (bc[pos + 1] >= OP2_BRANCH_FIRST && bc[pos + 1] <= OP2_BRANCH_LAST))
                CHECK_LABEL_TARGET(pos + 2, (int32_t)get_u32(bc + pos + 2));
            pos += opcode_info2[bc[pos + 1]].size;
            continue;
        }
        len = short_opcode_info(op).size;
        if (!bc_kind_op_ok(b->func_kind, op)) {
            JS_ThrowInternalError(s->ctx,
                "invalid function bytecode (opcode in wrong function kind)");
            goto fail;
        }
        switch (short_opcode_info(op).fmt) {
        case OP_FMT_label:
        case OP_FMT_label_u16:
        case OP_FMT_label_loc_i32:
            CHECK_LABEL_TARGET(pos + 1, (int32_t)get_u32(bc + pos + 1));
            break;
        case OP_FMT_label8:
            CHECK_LABEL_TARGET(pos + 1, (int8_t)bc[pos + 1]);
            break;
        case OP_FMT_label16:
            CHECK_LABEL_TARGET(pos + 1, (int16_t)get_u16(bc + pos + 1));
            break;
        case OP_FMT_atom_label_u8:
        case OP_FMT_atom_label_u16:
            CHECK_LABEL_TARGET(pos + 5, (int32_t)get_u32(bc + pos + 5));
            break;
        case OP_FMT_const:
            if (op == OP_switch) {
                uint32_t cp_idx = get_u32(bc + pos + 1);
                uint64_t tbytes;
                JSString* tbl;
                uint32_t count, k;
                if (cp_idx >= (uint32_t)b->cpool_count)
                    goto fail;
                if (JS_VALUE_GET_TAG(b->cpool[cp_idx]) != JS_TAG_STRING)
                    goto fail;
                tbl = JS_VALUE_GET_STRING(b->cpool[cp_idx]);
                tbytes = ((uint64_t)tbl->len) << tbl->is_wide_char;
                if (tbytes < 8)
                    goto fail;
                count = switch_tbl_get(tbl->u.str8 + 4);
                if (tbytes < 8 + (uint64_t)count * 4)
                    goto fail;
                for (k = 0; k < count; k++) {
                    int32_t off = (int32_t)switch_tbl_get(
                        tbl->u.str8 + 8 + k * 4);
                    if (off != 0)
                        CHECK_LABEL_TARGET(pos, off);
                }
            } else if (op == OP_fclosure) {
                uint32_t cp_idx = get_u32(bc + pos + 1);
                if (cp_idx >= (uint32_t)b->cpool_count || JS_VALUE_GET_TAG(b->cpool[cp_idx]) != JS_TAG_FUNCTION_BYTECODE) {
                    JS_ThrowInternalError(s->ctx,
                        "invalid function bytecode (cpool closure)");
                    goto fail;
                }
            }
            break;
        case OP_FMT_const8:
            if (op == OP_fclosure8) {
                uint32_t cp_idx = bc[pos + 1];
                if (cp_idx >= (uint32_t)b->cpool_count || JS_VALUE_GET_TAG(b->cpool[cp_idx]) != JS_TAG_FUNCTION_BYTECODE) {
                    JS_ThrowInternalError(s->ctx,
                        "invalid function bytecode (cpool closure)");
                    goto fail;
                }
            }
            break;
        default:
            break;
        }
        pos += len;
    }
#undef CHECK_LABEL_TARGET
    if (has_regexp && bc_check_regexp_sites(s->ctx, b, targets))
        goto fail;
    if (JS_ValidateFunctionStackSize(s, b))
        goto fail;
    if (JS_ValidateChildClosureVars(s, b))
        goto fail;
    ret = 0;
fail:
    js_free(s->ctx, start_map);
    if (ret < 0) {
        if (!JS_HasException(s->ctx)) {
            JS_ThrowSyntaxError(s->ctx, "invalid branch target (pos=%u)",
                (unsigned int)pos);
        }
        s->error_state = -1;
    }
    return ret;
}

typedef enum {
    BC_SLOT_ROOT,
    BC_SLOT_CATCH,
    BC_SLOT_RET,
    BC_SLOT_CTOR,
} BCSlotKind;

#define BC_CATCH_ITER 0
#define BC_CATCH_AWAIT_NEXT (-1)
#define BC_ROOT_PROLOGUE 0
#define BC_ROOT_BODY 1
#define BC_SLOTS_INLINE 16
#define BC_STATE_UNSEEN 0xffffffffu

typedef struct {
    int parent;
    int arg;
    int catch_node;
    int label_node;
    uint16_t depth1;
    uint8_t kind : 2;
    uint8_t root : 1;
    uint8_t edge_done : 1;
} BCSlot;

_Static_assert(sizeof(BCSlot) == 20, "BCSlot is five words");

typedef struct BCStackSizeState {
    const uint8_t* bc;
    int bc_len;
    int stack_size_max;
    int stack_len_max;
    uint32_t* state_tab;
    uint16_t* state_hi;
    int* pc_stack;
    int pc_stack_len;
    int pc_stack_size;
    BCSlot* slots;
    int slot_count;
    int slot_size;
    int* slot_hash;
    uint32_t slot_hash_size;
    int slot_hash_shift;
    int slot_last;
    BCSlot slots_inline[BC_SLOTS_INLINE];
} BCStackSizeState;

static uint32_t bc_slot_hash_of(const BCStackSizeState* s, int parent, int depth,
    int kind, int arg)
{
    uint64_t x = ((uint64_t)(uint32_t)parent << 32 | (uint32_t)arg)
        ^ (uint64_t)((uint32_t)depth << 2 | (uint32_t)kind) << 40
        ^ (uint64_t)(uintptr_t)s->slot_hash;
    x ^= x >> 29;
    return (uint32_t)((x * 0x9e3779b97f4a7c15ULL) >> s->slot_hash_shift);
}

static inline int bc_slot_depth(const BCSlot* n)
{
    return (int)n->depth1 - 1;
}

static BOOL bc_slot_is(const BCSlot* n, int parent, int depth, int kind, int arg)
{
    return n->parent == parent && bc_slot_depth(n) == depth && n->kind == kind && n->arg == arg;
}

static void bc_slot_index(BCStackSizeState* s, int i)
{
    const BCSlot* n = &s->slots[i];
    uint32_t mask = s->slot_hash_size - 1;
    uint32_t h = bc_slot_hash_of(s, n->parent, bc_slot_depth(n), n->kind, n->arg) & mask;

    while (s->slot_hash[h] != 0)
        h = (h + 1) & mask;
    s->slot_hash[h] = i;
}

static int bc_slot_grow(JSContext* ctx, BCStackSizeState* s)
{
    if (s->slot_count == s->slot_size) {
        int new_size = s->slot_size * 2;
        BCSlot* slots = s->slots == s->slots_inline ? NULL : s->slots;
        slots = js_realloc(ctx, slots, sizeof(*slots) * (size_t)new_size);
        if (!slots)
            return -1;
        if (s->slots == s->slots_inline)
            memcpy(slots, s->slots_inline, sizeof(s->slots_inline));
        s->slots = slots;
        s->slot_size = new_size;
    }
    if (s->slot_count > 0xffff && !s->state_hi) {
        s->state_hi = js_mallocz(ctx, sizeof(*s->state_hi) * (size_t)s->bc_len);
        if (!s->state_hi)
            return -1;
    }
    if (s->slot_count >= BC_SLOTS_INLINE && (uint32_t)s->slot_count * 4 >= s->slot_hash_size * 3) {
        uint32_t size = s->slot_hash_size ? s->slot_hash_size * 2 : BC_SLOTS_INLINE * 4;
        int* hash = js_mallocz(ctx, sizeof(*hash) * (size_t)size);
        int i;
        if (!hash)
            return -1;
        js_free(ctx, s->slot_hash);
        s->slot_hash = hash;
        s->slot_hash_size = size;
        s->slot_hash_shift = 64 - ctz32(size);
        for (i = 2; i < s->slot_count; i++)
            bc_slot_index(s, i);
    }
    return 0;
}

static int bc_slot_push(JSContext* ctx, BCStackSizeState* s, int parent,
    int depth, int kind, int arg)
{
    BCSlot* n;
    int i;

    if (bc_slot_is(&s->slots[s->slot_last], parent, depth, kind, arg))
        return s->slot_last;
    if (s->slot_hash_size == 0) {
        for (i = 2; i < s->slot_count; i++) {
            if (bc_slot_is(&s->slots[i], parent, depth, kind, arg))
                return i;
        }
    } else {
        uint32_t mask = s->slot_hash_size - 1;
        uint32_t h = bc_slot_hash_of(s, parent, depth, kind, arg) & mask;
        while ((i = s->slot_hash[h]) != 0) {
            if (bc_slot_is(&s->slots[i], parent, depth, kind, arg))
                return s->slot_last = i;
            h = (h + 1) & mask;
        }
    }
    if (bc_slot_grow(ctx, s))
        return -1;
    i = s->slot_count++;
    n = &s->slots[i];
    n->parent = parent;
    n->depth1 = (uint16_t)(depth + 1);
    n->kind = (uint8_t)kind;
    n->arg = arg;
    n->root = s->slots[parent].root;
    n->edge_done = 0;
    n->catch_node = kind == BC_SLOT_CATCH ? i : s->slots[parent].catch_node;
    n->label_node = kind == BC_SLOT_CATCH && arg > 0 ? i : s->slots[parent].label_node;
    if (s->slot_hash_size != 0)
        bc_slot_index(s, i);
    return i;
}

static inline int bc_state_slot(const BCStackSizeState* s, int pos)
{
    int slot = (int)(s->state_tab[pos] & 0xffff);

    if (unlikely(s->state_hi))
        slot |= (int)s->state_hi[pos] << 16;
    return slot;
}

static int bc_stack_check(JSContext* ctx, BCStackSizeState* s,
    int pos, int op, int stack_len, int slot)
{
    uint32_t v;

    if ((unsigned)pos >= (unsigned)s->bc_len) {
        JS_ThrowInternalError(ctx,
            "invalid function bytecode (branch target 0x%02x out of range)",
            op);
        return -1;
    }
    if (stack_len > s->stack_len_max) {
        s->stack_len_max = stack_len;
        if (s->stack_len_max > s->stack_size_max) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (stack_size)");
            return -1;
        }
    }
    v = (uint32_t)stack_len << 16 | (uint32_t)(slot & 0xffff);
    if (s->state_tab[pos] != BC_STATE_UNSEEN) {
        if (s->state_tab[pos] >> 16 != (uint32_t)stack_len) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (inconsistent stack size)");
            return -1;
        }
        if (bc_state_slot(s, pos) != slot) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (inconsistent stack types)");
            return -1;
        }
        return 0;
    }
    s->state_tab[pos] = v;
    if (unlikely(s->state_hi))
        s->state_hi[pos] = (uint16_t)(slot >> 16);
    if (s->pc_stack_len == s->pc_stack_size) {
        int new_size = s->pc_stack_size ? s->pc_stack_size * 2 : 64;
        int* pc_stack = js_realloc(ctx, s->pc_stack,
            sizeof(*pc_stack) * (size_t)new_size);
        if (!pc_stack)
            return -1;
        s->pc_stack = pc_stack;
        s->pc_stack_size = new_size;
    }
    s->pc_stack[s->pc_stack_len++] = pos;
    return 0;
}

static BOOL bc_slot_is_top(const BCStackSizeState* s, int slot, int depth, int kind)
{
    return bc_slot_depth(&s->slots[slot]) == depth && s->slots[slot].kind == kind;
}

static BOOL bc_cpool_is_internal(const JSFunctionBytecode* b, uint32_t idx)
{
    int tag = JS_VALUE_GET_TAG(b->cpool[idx]);
    return tag == JS_TAG_FUNCTION_BYTECODE || tag == JS_TAG_MODULE;
}

static int bc_push_const_slot(JSContext* ctx, BCStackSizeState* s,
    const JSFunctionBytecode* b, uint32_t idx, int d, int* pslot)
{
    JSFunctionBytecode* fb;
    int slot;

    if (!bc_cpool_is_internal(b, idx))
        return 0;
    if (JS_VALUE_GET_TAG(b->cpool[idx]) == JS_TAG_MODULE)
        return 1;
    fb = JS_VALUE_GET_PTR(b->cpool[idx]);
    slot = bc_slot_push(ctx, s, *pslot, d, BC_SLOT_CTOR, fb->func_kind == JS_FUNC_NORMAL);
    if (slot < 0)
        return -1;
    *pslot = slot;
    return 0;
}

static const uint8_t bc_slot_ops[256] = {
    [OP_catch] = 1,
    [OP_ret] = 1,
    [OP_for_of_start] = 1,
    [OP_for_await_of_start] = 1,
    [OP_for_of_next] = 1,
    [OP_for_await_of_next] = 1,
    [OP_for_await_catch_body] = 1,
    [OP_nip_catch] = 1,
    [OP_define_class] = 1,
    [OP_define_class_computed] = 1,
    [OP_push_const] = 1,
#if SHORT_OPCODES
    [OP_push_const8] = 1,
#endif
    [OP_ext] = 1,
    [OP_initial_yield] = 1,
    [OP_yield] = 1,
    [OP_yield_star] = 1,
    [OP_async_yield_star] = 1,
    [OP_await] = 1,
    [OP_return_async] = 1,
    [OP_drop] = 1,
    [OP_nip] = 1,
    [OP_nip1] = 1,
    [OP_swap] = 1,
    [OP_iterator_get_value_done] = 1,
    [OP_iterator_close] = 1,
};

static void bc_stack_type_error(JSContext* ctx, int pos)
{
    JS_ThrowInternalError(ctx,
        "invalid function bytecode (stack value type, pos=%u)", (unsigned int)pos);
}

static int bc_stack_types(JSContext* ctx, BCStackSizeState* s,
    const JSFunctionBytecode* b, int pos, int op, int d, int n_pop,
    int* pslot, int* pstack_len)
{
    const uint8_t* bc = s->bc;
    int slot = *pslot;
    int top = bc_slot_depth(&s->slots[slot]);
    int floor = d - n_pop;
    int parent, i, r;

    switch (op) {
    case OP_drop:
        if (top == d - 1)
            slot = s->slots[slot].parent;
        break;
    case OP_nip:
        if (top >= d - 1)
            goto invalid;
        if (top == d - 2)
            slot = s->slots[slot].parent;
        break;
    case OP_nip1:
        if (top >= d - 2)
            goto invalid;
        if (top == d - 3)
            slot = s->slots[slot].parent;
        break;
    case OP_swap:
        if (top < floor)
            break;
        parent = s->slots[slot].parent;
        if (!bc_slot_is_top(s, slot, d - 1, BC_SLOT_CATCH) || s->slots[slot].arg <= 0
            || bc_slot_depth(&s->slots[parent]) >= floor)
            goto invalid;
        slot = bc_slot_push(ctx, s, parent, d - 2, BC_SLOT_CATCH, s->slots[slot].arg);
        break;
    case OP_catch:
        i = pos + 1 + (int32_t)get_u32(bc + pos + 1);
        if (i <= 0)
            goto invalid;
        slot = bc_slot_push(ctx, s, slot, d, BC_SLOT_CATCH, i);
        break;
    case OP_ret:
        if (!bc_slot_is_top(s, slot, d - 1, BC_SLOT_RET))
            goto invalid;
        slot = s->slots[slot].parent;
        break;
    case OP_for_of_start:
    case OP_for_await_of_start:
        if (top >= floor)
            goto invalid;
        slot = bc_slot_push(ctx, s, slot, d + 1, BC_SLOT_CATCH, BC_CATCH_ITER);
        break;
    case OP_for_of_next:
        i = d - 1 - bc[pos + 1];
        for (r = slot; bc_slot_depth(&s->slots[r]) > i; r = s->slots[r].parent) { }
        if (!bc_slot_is_top(s, r, i, BC_SLOT_CATCH) || s->slots[r].arg != BC_CATCH_ITER)
            goto invalid;
        break;
    case OP_for_await_of_next:
        if (!bc_slot_is_top(s, slot, d - 1, BC_SLOT_CATCH))
            goto invalid;
        parent = s->slots[slot].parent;
        if (bc_slot_depth(&s->slots[parent]) >= floor)
            goto invalid;
        slot = bc_slot_push(ctx, s, parent, d - 1, BC_SLOT_CATCH, BC_CATCH_AWAIT_NEXT);
        break;
    case OP_for_await_catch_body:
        if (!bc_slot_is_top(s, slot, d - 3, BC_SLOT_CATCH))
            goto invalid;
        i = pos + 1 + (int32_t)get_u32(bc + pos + 1);
        if (i <= 0)
            goto invalid;
        slot = bc_slot_push(ctx, s, s->slots[slot].parent, d - 3, BC_SLOT_CATCH, i);
        break;
    case OP_iterator_get_value_done:
        if (top >= d - 1)
            goto invalid;
        break;
    case OP_iterator_close:
        if (bc_slot_is_top(s, slot, d - 1, BC_SLOT_CATCH))
            slot = s->slots[slot].parent;
        if (bc_slot_depth(&s->slots[slot]) >= floor)
            goto invalid;
        break;
    case OP_nip_catch:
        r = s->slots[slot].catch_node;
        if (top >= d - 1) {
            goto invalid;
        } else if (r < 0) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (nip_catch: no catch op)");
            return -1;
        }
        *pstack_len = s->slots[r].depth1;
        slot = s->slots[r].parent;
        break;
    case OP_define_class:
    case OP_define_class_computed:
        if (!bc_slot_is_top(s, slot, d - 1, BC_SLOT_CTOR) || !s->slots[slot].arg)
            goto invalid;
        slot = s->slots[slot].parent;
        if (bc_slot_depth(&s->slots[slot]) >= floor)
            goto invalid;
        break;
    case OP_push_const:
        r = bc_push_const_slot(ctx, s, b, get_u32(bc + pos + 1), d, &slot);
        if (r)
            goto cpool;
        break;
#if SHORT_OPCODES
    case OP_push_const8:
        r = bc_push_const_slot(ctx, s, b, bc[pos + 1], d, &slot);
        if (r)
            goto cpool;
        break;
#endif
    case OP_ext:
        if (top >= floor)
            goto invalid;
        if ((bc[pos + 1] == OP2_call_method1_imm8 && bc[pos + 6] == 1 && bc_cpool_is_internal(b, bc[pos + 7]))
            || (bc[pos + 1] == OP2_call_method1_const && bc_cpool_is_internal(b, get_u32(bc + pos + 6))))
            goto invalid;
        break;
    case OP_initial_yield:
        if (slot != BC_ROOT_PROLOGUE)
            goto invalid;
        slot = BC_ROOT_BODY;
        break;
    case OP_yield:
    case OP_yield_star:
    case OP_async_yield_star:
    case OP_await:
    case OP_return_async:
        if (top >= floor || s->slots[slot].root != BC_ROOT_BODY)
            goto invalid;
        break;
    default:
        goto invalid;
    }
    if (slot < 0)
        return -1;
    *pslot = slot;
    return 0;
cpool:
    if (r < 0)
        return -1;
invalid:
    bc_stack_type_error(ctx, pos);
    return -1;
}

static int JS_ValidateFunctionStackSize(BCReaderState* s, JSFunctionBytecode* b)
{
    JSContext* ctx = s->ctx;
    BCStackSizeState s_s, *ss = &s_s;
    const uint8_t* bc = b->byte_code_buf;
    int bc_len = b->byte_code_len;
    int diff, n_pop, pos_next, stack_len, pos, op, slot, new_slot, handler, depth, i;
    const JSOpCode* oi;
    int ret = -1;

    ss->state_tab = js_malloc(ctx, sizeof(ss->state_tab[0]) * (size_t)bc_len);
    if (!ss->state_tab)
        return -1;
    memset(ss->state_tab, 0xff, sizeof(ss->state_tab[0]) * (size_t)bc_len);
    ss->state_hi = NULL;

    ss->bc = bc;
    ss->bc_len = bc_len;
    ss->stack_size_max = b->stack_size;
    ss->stack_len_max = 0;
    ss->pc_stack = NULL;
    ss->pc_stack_len = 0;
    ss->pc_stack_size = 0;
    ss->slots = ss->slots_inline;
    ss->slot_size = BC_SLOTS_INLINE;
    ss->slot_count = 2;
    ss->slot_hash = NULL;
    ss->slot_hash_size = 0;
    ss->slot_hash_shift = 0;
    ss->slot_last = 0;
    for (i = BC_ROOT_PROLOGUE; i <= BC_ROOT_BODY; i++) {
        BCSlot* n = &ss->slots_inline[i];
        n->parent = i;
        n->depth1 = 0;
        n->arg = 0;
        n->catch_node = -1;
        n->label_node = -1;
        n->kind = BC_SLOT_ROOT;
        n->root = (uint8_t)i;
        n->edge_done = 0;
    }

    if (bc_stack_check(ctx, ss, 0, OP_invalid, 0,
            (b->func_kind & JS_FUNC_GENERATOR) ? BC_ROOT_PROLOGUE : BC_ROOT_BODY))
        goto fail;

    while (ss->pc_stack_len > 0) {
        pos = ss->pc_stack[--ss->pc_stack_len];
        depth = (int)(ss->state_tab[pos] >> 16);
        stack_len = depth;
        slot = bc_state_slot(ss, pos);
        op = bc[pos];
        if (op == OP_ext) {
            oi = &opcode_info2[bc[pos + 1]];
        } else {
            oi = &short_opcode_info(op);
        }
        pos_next = pos + oi->size;
        n_pop = oi->n_pop;
        if (oi->fmt == OP_FMT_npop || oi->fmt == OP_FMT_npop_u16) {
            n_pop += get_u16(bc + pos + 1);
        } else {
#if SHORT_OPCODES
            if (oi->fmt == OP_FMT_npopx) {
                n_pop += op - OP_call0;
            }
#endif
        }

        if (stack_len < n_pop) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (stack underflow)");
            goto fail;
        }
        if (op == OP_for_of_next && stack_len < 3 + (int)bc[pos + 1]) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (for_of_next depth)");
            goto fail;
        }
        if (op == OP_copy_data_properties) {
            int m = bc[pos + 1];
            int need = 1 + max_int(m & 3, max_int((m >> 2) & 7, (m >> 5) & 7));
            if (stack_len < need) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (copy_data_properties depth)");
                goto fail;
            }
        }
        stack_len += oi->n_push - n_pop;
        if (stack_len > ss->stack_len_max) {
            ss->stack_len_max = stack_len;
            if (ss->stack_len_max > ss->stack_size_max) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (stack_size)");
                goto fail;
            }
        }
        if (slot > BC_ROOT_BODY || bc_slot_ops[op]) {
            new_slot = slot;
            if (bc_slot_ops[op] == 0) {
                if (unlikely(bc_slot_depth(&ss->slots[slot]) >= depth - n_pop)) {
                    bc_stack_type_error(ctx, pos);
                    goto fail;
                }
            } else if (bc_stack_types(ctx, ss, b, pos, op, depth, n_pop, &new_slot, &stack_len)) {
                goto fail;
            }
            handler = (op == OP_catch || op == OP_for_await_catch_body) ? slot : new_slot;
            handler = ss->slots[handler].label_node;
            if (handler >= 0 && unlikely(!ss->slots[handler].edge_done)) {
                BCSlot* h = &ss->slots[handler];
                h->edge_done = 1;
                if (bc_stack_check(ctx, ss, h->arg, op, h->depth1, h->parent))
                    goto fail;
            }
            slot = new_slot;
        }
        switch (op) {
        case OP_ext:
            if (bc[pos + 1] >= OP2_BRANCH_FIRST && bc[pos + 1] <= OP2_BRANCH_LAST) {
                diff = get_u32(bc + pos + 2);
                if (bc_stack_check(ctx, ss, pos + 2 + diff, op, stack_len,
                        slot))
                    goto fail;
            }
            break;
        case OP_tail_call:
        case OP_tail_call_method:
        case OP_return:
        case OP_return_undef:
        case OP_return_async:
        case OP_throw:
        case OP_throw_error:
        case OP_ret:
            goto done_insn;
        case OP_goto:
#if SHORT_OPCODES
        case OP_inc_loc_goto:
#endif
            diff = get_u32(bc + pos + 1);
            pos_next = pos + 1 + diff;
            break;
#if SHORT_OPCODES
        case OP_goto16:
            diff = (int16_t)get_u16(bc + pos + 1);
            pos_next = pos + 1 + diff;
            break;
        case OP_goto8:
            diff = (int8_t)bc[pos + 1];
            pos_next = pos + 1 + diff;
            break;
        case OP_if_true8:
        case OP_if_false8:
            diff = (int8_t)bc[pos + 1];
            if (bc_stack_check(ctx, ss, pos + 1 + diff, op, stack_len,
                    slot))
                goto fail;
            break;
#endif
        case OP_if_true:
        case OP_if_false:
        case OP_lt_if_false:
        case OP_lte_if_false:
        case OP_gt_if_false:
        case OP_gte_if_false:
        case OP_strict_eq_if_false:
        case OP_strict_neq_if_false:
        case OP_strict_eq_if_true:
        case OP_strict_neq_if_true:
#if SHORT_OPCODES
        case OP_if_not_nullish:
        case OP_get_length_lt_if_false:
        case OP_inc_loc_lt_imm_goto:
#endif
            diff = get_u32(bc + pos + 1);
            if (bc_stack_check(ctx, ss, pos + 1 + diff, op, stack_len,
                    slot))
                goto fail;
            break;
        case OP_switch: {
            const uint8_t* t = JS_VALUE_GET_STRING(b->cpool[get_u32(bc + pos + 1)])
                                   ->u.str8;
            uint32_t count = switch_tbl_get(t + 4), k;
            for (k = 0; k < count; k++) {
                int32_t off = (int32_t)switch_tbl_get(t + 8 + k * 4);
                if (off != 0 && bc_stack_check(ctx, ss, pos + off, op, stack_len, slot))
                    goto fail;
            }
        } break;
        case OP_gosub:
            diff = get_u32(bc + pos + 1);
            new_slot = bc_slot_push(ctx, ss, slot, depth, BC_SLOT_RET, 0);
            if (new_slot < 0 || bc_stack_check(ctx, ss, pos + 1 + diff, op, stack_len + 1, new_slot))
                goto fail;
            break;
        case OP_with_get_var:
        case OP_with_delete_var:
            diff = get_u32(bc + pos + 5);
            if (bc_stack_check(ctx, ss, pos + 5 + diff, op, stack_len + 1,
                    slot))
                goto fail;
            break;
        case OP_with_make_ref:
        case OP_with_get_ref:
            diff = get_u32(bc + pos + 5);
            if (bc_stack_check(ctx, ss, pos + 5 + diff, op, stack_len + 2,
                    slot))
                goto fail;
            break;
        case OP_with_put_var:
            diff = get_u32(bc + pos + 5);
            if (bc_stack_check(ctx, ss, pos + 5 + diff, op, stack_len - 1,
                    slot))
                goto fail;
            break;
        default:
            break;
        }
        if (bc_stack_check(ctx, ss, pos_next, op, stack_len, slot))
            goto fail;
    done_insn:;
    }
    ret = 0;
fail:
    js_free(ctx, ss->pc_stack);
    js_free(ctx, ss->state_tab);
    js_free(ctx, ss->state_hi);
    js_free(ctx, ss->slot_hash);
    if (ss->slots != ss->slots_inline)
        js_free(ctx, ss->slots);
    return ret;
}

static JSValue JS_ReadBigInt(BCReaderState* s)
{
    JSValue obj = JS_UNDEFINED;
    uint32_t len, i, n;
    JSBigInt* p;
    js_limb_t v;
    uint8_t v8;

    if (bc_get_leb128(s, &len))
        goto fail;
    bc_read_trace(s, "len=%" PRId64 "\n", (int64_t)len);
    if (len == 0) {
        bc_read_trace(s, "}\n");
        return __JS_NewShortBigInt(s->ctx, 0);
    }
    p = js_bigint_new(s->ctx, (len - 1) / (JS_LIMB_BITS / 8) + 1);
    if (!p)
        goto fail;
    obj = JS_MKPTR(JS_TAG_BIG_INT, p);
    for (i = 0; i < len / (JS_LIMB_BITS / 8); i++) {
#if JS_LIMB_BITS == 32
        if (bc_get_u32(s, &v))
            goto fail;
#else
        if (bc_get_u64(s, &v))
            goto fail;
#endif
        p->tab[i] = v;
    }
    n = len % (JS_LIMB_BITS / 8);
    if (n != 0) {
        int shift;
        v = 0;
        for (i = 0; i < n; i++) {
            if (bc_get_u8(s, &v8))
                goto fail;
            v |= (js_limb_t)v8 << (i * 8);
        }
        shift = JS_LIMB_BITS - n * 8;
        if (shift != 0) {
            v = (js_slimb_t)(v << shift) >> shift;
        }
        p->tab[p->len - 1] = v;
    }
    bc_read_trace(s, "}\n");
    return JS_CompactBigInt(s->ctx, p);
fail:
    JS_FreeValue(s->ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadObjectRec(BCReaderState* s);

static int BC_add_object_ref1(BCReaderState* s, JSObject* p)
{
    if (s->allow_reference) {
        if (js_resize_array(s->ctx, (void*)&s->objects,
                sizeof(s->objects[0]),
                &s->objects_size, s->objects_count + 1))
            return -1;
        if (p)
            JS_DupValue(s->ctx, JS_MKPTR(JS_TAG_OBJECT, p));
        s->objects[s->objects_count++] = p;
    }
    return 0;
}

static int BC_add_object_ref(BCReaderState* s, JSValueConst obj)
{
    return BC_add_object_ref1(s, JS_VALUE_GET_OBJ(obj));
}

static JSValue JS_ReadFunctionTag(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSFunctionBytecode bc, *b;
    JSValue obj = JS_UNDEFINED;
    uint16_t v16;
    uint8_t v8;
    int idx, i, local_count;
    int cpool_offset, byte_code_offset;
    int closure_var_offset, vardefs_offset;
    uint64_t function_size;

    memset(&bc, 0, sizeof(bc));

    if (bc_get_u16(s, &v16))
        goto fail;
    idx = 0;
    bc.has_prototype = bc_get_flags(v16, &idx, 1);
    bc.has_simple_parameter_list = bc_get_flags(v16, &idx, 1);
    bc.is_derived_class_constructor = bc_get_flags(v16, &idx, 1);
    bc.need_home_object = bc_get_flags(v16, &idx, 1);
    bc.func_kind = bc_get_flags(v16, &idx, 2);
    bc.new_target_allowed = bc_get_flags(v16, &idx, 1);
    bc.super_call_allowed = bc_get_flags(v16, &idx, 1);
    bc.super_allowed = bc_get_flags(v16, &idx, 1);
    bc.arguments_allowed = bc_get_flags(v16, &idx, 1);
    bc.has_debug = bc_get_flags(v16, &idx, 1);
    bc.is_direct_or_indirect_eval = bc_get_flags(v16, &idx, 1);
    bc.read_only_bytecode = s->is_rom_data;
    if (bc_get_u8(s, &v8))
        goto fail;
    bc.js_mode = v8;
    if (bc_get_atom(s, &bc.func_name))
        goto fail;
    if (bc_get_leb128_u16(s, &bc.arg_count))
        goto fail;
    if (bc_get_leb128_u16(s, &bc.var_count))
        goto fail;
    if (bc_get_leb128_u16(s, &bc.defined_arg_count))
        goto fail;
    if (bc_get_leb128_u16(s, &bc.stack_size))
        goto fail;
    if (bc_get_leb128_u16(s, &bc.var_ref_count))
        goto fail;
    if (bc_get_leb128_int(s, &bc.closure_var_count))
        goto fail;
    if (bc_get_leb128_int(s, &bc.cpool_count))
        goto fail;
    if (bc_get_leb128_int(s, &bc.byte_code_len))
        goto fail;
    if (bc_get_leb128_int(s, &local_count))
        goto fail;
    if (bc.closure_var_count < 0 || bc.cpool_count < 0 || bc.byte_code_len < 0) {
        JS_ThrowInternalError(ctx, "invalid function bytecode (negative count)");
        goto fail;
    }
    {
        uint64_t avail = (uint64_t)(s->buf_end - s->ptr);
        if ((uint64_t)local_count > avail || (uint64_t)bc.closure_var_count > avail || (uint64_t)bc.cpool_count > avail || (uint64_t)bc.byte_code_len > avail) {
            JS_ThrowInternalError(ctx,
                "invalid function bytecode (count exceeds buffer)");
            goto fail;
        }
    }
    if (local_count != (int)bc.arg_count + (int)bc.var_count) {
        JS_ThrowInternalError(ctx, "invalid function bytecode (local_count)");
        goto fail;
    }
    if ((int)bc.defined_arg_count > (int)bc.arg_count) {
        JS_ThrowInternalError(ctx,
            "invalid function bytecode (defined_arg_count)");
        goto fail;
    }
    if (bc.stack_size >= 0xffff) {
        JS_ThrowInternalError(ctx, "invalid function bytecode (stack_size)");
        goto fail;
    }

    if (bc.has_debug) {
        function_size = sizeof(*b);
    } else {
        function_size = offsetof(JSFunctionBytecode, debug);
    }
    cpool_offset = function_size;
    function_size += (uint64_t)bc.cpool_count * sizeof(*bc.cpool);
    vardefs_offset = function_size;
    function_size += (uint64_t)local_count * sizeof(*bc.vardefs);
    closure_var_offset = function_size;
    function_size += (uint64_t)bc.closure_var_count * sizeof(*bc.closure_var);
    byte_code_offset = function_size;
    if (!bc.read_only_bytecode) {
        function_size += bc.byte_code_len;
    }

    if (function_size > INT32_MAX) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }

    b = js_mallocz(ctx, function_size);
    if (!b)
        goto fail;

    memcpy(b, &bc, offsetof(JSFunctionBytecode, debug));
    if (local_count != 0) {
        b->vardefs = (void*)((uint8_t*)b + vardefs_offset);
    }
    if (b->closure_var_count != 0) {
        b->closure_var = (void*)((uint8_t*)b + closure_var_offset);
    }
    if (b->cpool_count != 0) {
        b->cpool = (void*)((uint8_t*)b + cpool_offset);
    }

    js_rc(b)->ref_count = 1;
    add_gc_object(ctx->rt, &b->header, JS_GC_OBJ_TYPE_FUNCTION_BYTECODE);

    obj = JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, b);

#ifdef DUMP_READ_OBJECT
    bc_read_trace(s, "name: ");
    print_atom(s->ctx, b->func_name);
    printf("\n");
#endif
    bc_read_trace(s, "args=%d vars=%d defargs=%d closures=%d cpool=%d\n",
        b->arg_count, b->var_count, b->defined_arg_count,
        b->closure_var_count, b->cpool_count);
    bc_read_trace(s, "stack=%d bclen=%d locals=%d\n",
        b->stack_size, b->byte_code_len, local_count);
    b->tc_frame_extra = (uint32_t)((sizeof(JSValue) * ((size_t)b->var_count + b->stack_size)
        + sizeof(JSVarRef*) * (size_t)b->var_ref_count + 15u) & ~(size_t)15u);

    if (local_count != 0) {
        bc_read_trace(s, "vars {\n");
        for (i = 0; i < local_count; i++) {
            JSBytecodeVarDef* vd = &b->vardefs[i];
            if (bc_get_atom(s, &vd->var_name))
                goto fail;
            if (bc_get_leb128_int(s, &vd->scope_next))
                goto fail;
            vd->scope_next--;
            if (i >= (int)bc.arg_count && (vd->scope_next < ARG_SCOPE_END || vd->scope_next >= (int)bc.var_count)) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (scope_next)");
                goto fail;
            }
            if (bc_get_leb128_u16(s, &vd->var_ref_idx))
                goto fail;
            if (bc_get_u8(s, &v8))
                goto fail;
            idx = 0;
            vd->var_kind = bc_get_flags(v8, &idx, 4);
            vd->is_const = bc_get_flags(v8, &idx, 1);
            vd->is_lexical = bc_get_flags(v8, &idx, 1);
            vd->is_captured = bc_get_flags(v8, &idx, 1);
            vd->has_scope = bc_get_flags(v8, &idx, 1);
            if (vd->is_captured && vd->var_ref_idx >= bc.var_ref_count) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (var_ref_idx)");
                goto fail;
            }
#ifdef DUMP_READ_OBJECT
            bc_read_trace(s, "name: ");
            print_atom(s->ctx, vd->var_name);
            printf("\n");
#endif
        }
        bc_read_trace(s, "}\n");
    }
    if (b->closure_var_count != 0) {
        bc_read_trace(s, "closure vars {\n");
        for (i = 0; i < b->closure_var_count; i++) {
            JSClosureVar* cv = &b->closure_var[i];
            int var_idx;
            if (bc_get_atom(s, &cv->var_name))
                goto fail;
            if (bc_get_leb128_int(s, &var_idx))
                goto fail;
            if (var_idx < 0 || var_idx > 0xffff) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (closure var_idx)");
                goto fail;
            }
            cv->var_idx = var_idx;
            if (bc_get_u16(s, &v16))
                goto fail;
            idx = 0;
            cv->closure_type = bc_get_flags(v16, &idx, 3);
            cv->is_const = bc_get_flags(v16, &idx, 1);
            cv->is_lexical = bc_get_flags(v16, &idx, 1);
            cv->var_kind = bc_get_flags(v16, &idx, 4);
            if (cv->var_name == JS_ATOM_NULL && (cv->closure_type == JS_CLOSURE_GLOBAL_REF || cv->closure_type == JS_CLOSURE_GLOBAL_DECL || cv->closure_type == JS_CLOSURE_GLOBAL)) {
                JS_ThrowInternalError(ctx,
                    "invalid function bytecode (closure var name)");
                goto fail;
            }
#ifdef DUMP_READ_OBJECT
            bc_read_trace(s, "name: ");
            print_atom(s->ctx, cv->var_name);
            printf("\n");
#endif
        }
        bc_read_trace(s, "}\n");
    }
    {
        bc_read_trace(s, "bytecode {\n");
        if (JS_ReadFunctionBytecode(s, b, byte_code_offset, b->byte_code_len))
            goto fail;
        bc_read_trace(s, "}\n");
    }
    if (b->has_debug) {
        bc_read_trace(s, "debug {\n");
        if (bc_get_atom(s, &b->debug.filename))
            goto fail;
#ifdef DUMP_READ_OBJECT
        bc_read_trace(s, "filename: ");
        print_atom(s->ctx, b->debug.filename);
        printf("\n");
#endif
        if (bc_get_leb128_int(s, &b->debug.pc2line_len))
            goto fail;
        if (b->debug.pc2line_len < 0 || (uint64_t)b->debug.pc2line_len > (uint64_t)(s->buf_end - s->ptr)) {
            JS_ThrowInternalError(ctx, "invalid debug section length");
            goto fail;
        }
        if (b->debug.pc2line_len) {
            b->debug.pc2line_buf = js_mallocz(ctx, b->debug.pc2line_len);
            if (!b->debug.pc2line_buf)
                goto fail;
            if (bc_get_buf(s, b->debug.pc2line_buf, b->debug.pc2line_len))
                goto fail;
        }
        if (bc_get_leb128_int(s, &b->debug.source_len))
            goto fail;
        if (b->debug.source_len < 0 || (uint64_t)b->debug.source_len > (uint64_t)(s->buf_end - s->ptr)) {
            JS_ThrowInternalError(ctx, "invalid debug section length");
            goto fail;
        }
        if (b->debug.source_len) {
            bc_read_trace(s, "source: %d bytes\n", b->debug.source_len);
            b->debug.source = js_mallocz(ctx, b->debug.source_len);
            if (!b->debug.source)
                goto fail;
            if (bc_get_buf(s, (uint8_t*)b->debug.source, b->debug.source_len))
                goto fail;
        }
        bc_read_trace(s, "}\n");
    }
    if (b->cpool_count != 0) {
        bc_read_trace(s, "cpool {\n");
        for (i = 0; i < b->cpool_count; i++) {
            JSValue val;
            val = JS_ReadObjectRec(s);
            if (JS_IsException(val))
                goto fail;
            b->cpool[i] = val;
        }
        bc_read_trace(s, "}\n");
    }
    if (JS_ValidateFunctionBytecode(s, b, b->byte_code_len))
        goto fail;
    b->realm = JS_DupContext(ctx);
    return obj;
fail:
    if (JS_IsUndefined(obj))
        JS_FreeAtom(ctx, bc.func_name);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadModule(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSValue obj = JS_UNDEFINED;
    JSModuleDef* m = NULL;
    JSAtom module_name;
    int i;
    uint8_t v8;

    if (bc_get_atom(s, &module_name))
        goto fail;
#ifdef DUMP_READ_OBJECT
    bc_read_trace(s, "name: ");
    print_atom(s->ctx, module_name);
    printf("\n");
#endif
    m = js_new_module_def(ctx, module_name);
    if (!m)
        goto fail;
    obj = JS_NewModuleValue(ctx, m);
    if (bc_get_leb128_int(s, &m->req_module_entries_count))
        goto fail;
    if (m->req_module_entries_count < 0 || (uint64_t)m->req_module_entries_count > (uint64_t)(s->buf_end - s->ptr))
        goto fail;
    if (m->req_module_entries_count != 0) {
        m->req_module_entries_size = m->req_module_entries_count;
        m->req_module_entries = js_mallocz(ctx, sizeof(m->req_module_entries[0]) * m->req_module_entries_size);
        if (!m->req_module_entries)
            goto fail;
        for (i = 0; i < m->req_module_entries_count; i++) {
            JSReqModuleEntry* rme = &m->req_module_entries[i];
            JSValue val;
            if (bc_get_atom(s, &rme->module_name))
                goto fail;
            val = JS_ReadObjectRec(s);
            if (JS_IsException(val))
                goto fail;
            rme->attributes = val;
        }
    }

    if (bc_get_leb128_int(s, &m->export_entries_count))
        goto fail;
    if (m->export_entries_count < 0 || (uint64_t)m->export_entries_count > (uint64_t)(s->buf_end - s->ptr))
        goto fail;
    if (m->export_entries_count != 0) {
        m->export_entries_size = m->export_entries_count;
        m->export_entries = js_mallocz(ctx, sizeof(m->export_entries[0]) * m->export_entries_size);
        if (!m->export_entries)
            goto fail;
        for (i = 0; i < m->export_entries_count; i++) {
            JSExportEntry* me = &m->export_entries[i];
            if (bc_get_u8(s, &v8))
                goto fail;
            me->export_type = v8;
            if (me->export_type == JS_EXPORT_TYPE_LOCAL) {
                if (bc_get_leb128_int(s, &me->u.local.var_idx))
                    goto fail;
            } else {
                if (bc_get_leb128_int(s, &me->u.req_module_idx))
                    goto fail;
                if ((uint32_t)me->u.req_module_idx >= (uint32_t)m->req_module_entries_count) {
                    JS_ThrowInternalError(ctx,
                        "invalid module bytecode (export req_module_idx)");
                    goto fail;
                }
                if (bc_get_atom(s, &me->local_name))
                    goto fail;
            }
            if (bc_get_atom(s, &me->export_name))
                goto fail;
        }
    }

    if (bc_get_leb128_int(s, &m->star_export_entries_count))
        goto fail;
    if (m->star_export_entries_count < 0 || (uint64_t)m->star_export_entries_count > (uint64_t)(s->buf_end - s->ptr))
        goto fail;
    if (m->star_export_entries_count != 0) {
        m->star_export_entries_size = m->star_export_entries_count;
        m->star_export_entries = js_mallocz(ctx, sizeof(m->star_export_entries[0]) * m->star_export_entries_size);
        if (!m->star_export_entries)
            goto fail;
        for (i = 0; i < m->star_export_entries_count; i++) {
            JSStarExportEntry* se = &m->star_export_entries[i];
            if (bc_get_leb128_int(s, &se->req_module_idx))
                goto fail;
            if ((uint32_t)se->req_module_idx >= (uint32_t)m->req_module_entries_count) {
                JS_ThrowInternalError(ctx,
                    "invalid module bytecode (star req_module_idx)");
                goto fail;
            }
        }
    }

    if (bc_get_leb128_int(s, &m->import_entries_count))
        goto fail;
    if (m->import_entries_count < 0 || (uint64_t)m->import_entries_count > (uint64_t)(s->buf_end - s->ptr))
        goto fail;
    if (m->import_entries_count != 0) {
        m->import_entries_size = m->import_entries_count;
        m->import_entries = js_mallocz(ctx, sizeof(m->import_entries[0]) * m->import_entries_size);
        if (!m->import_entries)
            goto fail;
        for (i = 0; i < m->import_entries_count; i++) {
            JSImportEntry* mi = &m->import_entries[i];
            uint8_t b8;
            if (bc_get_leb128_int(s, &mi->var_idx))
                goto fail;
            if (bc_get_u8(s, &b8))
                goto fail;
            mi->is_star = (b8 != 0);
            if (bc_get_atom(s, &mi->import_name))
                goto fail;
            if (bc_get_leb128_int(s, &mi->req_module_idx))
                goto fail;
            if ((uint32_t)mi->req_module_idx >= (uint32_t)m->req_module_entries_count) {
                JS_ThrowInternalError(ctx,
                    "invalid module bytecode (import req_module_idx)");
                goto fail;
            }
        }
    }

    if (bc_get_u8(s, &v8))
        goto fail;
    m->has_tla = (v8 != 0);

    m->func_obj = JS_ReadObjectRec(s);
    if (JS_IsException(m->func_obj))
        goto fail;
    if (JS_VALUE_GET_TAG(m->func_obj) != JS_TAG_FUNCTION_BYTECODE) {
        JS_ThrowInternalError(ctx, "invalid module bytecode (function)");
        goto fail;
    }
    {
        JSFunctionBytecode* fb = JS_VALUE_GET_PTR(m->func_obj);
        if (fb->func_kind != JS_FUNC_ASYNC) {
            JS_ThrowInternalError(ctx,
                "invalid module bytecode (function kind)");
            goto fail;
        }
    }
    if (JS_VALUE_GET_TAG(m->func_obj) == JS_TAG_FUNCTION_BYTECODE) {
        JSFunctionBytecode* fb = JS_VALUE_GET_PTR(m->func_obj);
        for (i = 0; i < m->export_entries_count; i++) {
            JSExportEntry* me = &m->export_entries[i];
            if (me->export_type == JS_EXPORT_TYPE_LOCAL && (uint32_t)me->u.local.var_idx >= (uint32_t)fb->closure_var_count) {
                JS_ThrowInternalError(ctx,
                    "invalid module bytecode (export var_idx)");
                goto fail;
            }
        }
        for (i = 0; i < m->import_entries_count; i++) {
            JSImportEntry* mi = &m->import_entries[i];
            if (!mi->is_star && (uint32_t)mi->var_idx >= (uint32_t)fb->closure_var_count) {
                JS_ThrowInternalError(ctx,
                    "invalid module bytecode (import var_idx)");
                goto fail;
            }
        }
    }
    return obj;
fail:
    if (m)
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_MODULE, m));
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadObjectTag(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSValue obj;
    uint32_t prop_count, i;
    JSAtom atom;
    JSValue val;
    int ret;

    obj = JS_NewObject(ctx);
    if (BC_add_object_ref(s, obj))
        goto fail;
    if (bc_get_leb128(s, &prop_count))
        goto fail;
    for (i = 0; i < prop_count; i++) {
        if (bc_get_atom(s, &atom))
            goto fail;
        if (unlikely(atom == JS_ATOM_NULL)) {
            JS_ThrowSyntaxError(ctx, "invalid property atom");
            goto fail;
        }
#ifdef DUMP_READ_OBJECT
        bc_read_trace(s, "propname: ");
        print_atom(s->ctx, atom);
        printf("\n");
#endif
        val = JS_ReadObjectRec(s);
        if (JS_IsException(val)) {
            JS_FreeAtom(ctx, atom);
            goto fail;
        }
        ret = JS_DefinePropertyValue(ctx, obj, atom, val, JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
        if (ret < 0)
            goto fail;
    }
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadArray(BCReaderState* s, int tag)
{
    JSContext* ctx = s->ctx;
    JSValue obj;
    uint32_t len, i;
    JSValue val;
    int ret, prop_flags;
    BOOL is_template;

    obj = JS_NewArray(ctx);
    if (BC_add_object_ref(s, obj))
        goto fail;
    is_template = (tag == BC_TAG_TEMPLATE_OBJECT);
    if (bc_get_leb128(s, &len))
        goto fail;
    for (i = 0; i < len; i++) {
        val = JS_ReadObjectRec(s);
        if (JS_IsException(val))
            goto fail;
        if (is_template)
            prop_flags = JS_PROP_ENUMERABLE;
        else
            prop_flags = JS_PROP_C_W_E;
        ret = JS_DefinePropertyValueUint32(ctx, obj, i, val,
            prop_flags);
        if (ret < 0)
            goto fail;
    }
    if (is_template) {
        val = JS_ReadObjectRec(s);
        if (JS_IsException(val))
            goto fail;
        if (!JS_IsUndefined(val)) {
            ret = JS_DefinePropertyValue(ctx, obj, JS_ATOM_raw, val, 0);
            if (ret < 0)
                goto fail;
        }
        JS_PreventExtensions(ctx, obj);
    }
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadTypedArray(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSValue obj = JS_UNDEFINED, array_buffer = JS_UNDEFINED;
    uint8_t array_tag;
    JSValueConst args[3];
    uint32_t offset, len, idx;

    if (bc_get_u8(s, &array_tag))
        return JS_EXCEPTION;
    if (array_tag >= JS_TYPED_ARRAY_COUNT)
        return JS_ThrowTypeError(ctx, "invalid typed array");
    if (bc_get_leb128(s, &len))
        return JS_EXCEPTION;
    if (bc_get_leb128(s, &offset))
        return JS_EXCEPTION;
    idx = s->objects_count;
    if (BC_add_object_ref1(s, NULL))
        goto fail;
    array_buffer = JS_ReadObjectRec(s);
    if (JS_IsException(array_buffer))
        return JS_EXCEPTION;
    if (!js_get_array_buffer(ctx, array_buffer)) {
        JS_FreeValue(ctx, array_buffer);
        return JS_EXCEPTION;
    }
    args[0] = array_buffer;
    args[1] = JS_NewInt64(ctx, offset);
    args[2] = JS_NewInt64(ctx, len);
    obj = js_typed_array_constructor(ctx, JS_UNDEFINED,
        3, args,
        JS_CLASS_UINT8C_ARRAY + array_tag);
    if (JS_IsException(obj))
        goto fail;
    if (s->allow_reference) {
        s->objects[idx] = JS_VALUE_GET_OBJ(JS_DupValue(ctx, obj));
    }
    JS_FreeValue(ctx, array_buffer);
    return obj;
fail:
    JS_FreeValue(ctx, array_buffer);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadArrayBuffer(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    uint32_t byte_length, max_byte_length;
    uint64_t max_byte_length_u64, *pmax_byte_length = NULL;
    JSValue obj;

    if (bc_get_leb128(s, &byte_length))
        return JS_EXCEPTION;
    if (bc_get_leb128(s, &max_byte_length))
        return JS_EXCEPTION;
    if (max_byte_length < byte_length)
        return JS_ThrowTypeError(ctx, "invalid array buffer");
    if (max_byte_length != UINT32_MAX) {
        max_byte_length_u64 = max_byte_length;
        pmax_byte_length = &max_byte_length_u64;
    }
    if (unlikely(s->buf_end - s->ptr < byte_length)) {
        bc_read_error_end(s);
        return JS_EXCEPTION;
    }
    obj = js_array_buffer_constructor3(ctx, JS_UNDEFINED,
        byte_length, pmax_byte_length,
        JS_CLASS_ARRAY_BUFFER,
        DYN_UNCONST(s->ptr),
        js_array_buffer_free, NULL,
        TRUE);
    if (JS_IsException(obj))
        goto fail;
    if (BC_add_object_ref(s, obj))
        goto fail;
    s->ptr += byte_length;
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadSharedArrayBuffer(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    uint32_t byte_length, max_byte_length;
    uint64_t max_byte_length_u64, *pmax_byte_length = NULL;
    uint8_t* data_ptr;
    JSValue obj;
    uint64_t u64;

    if (bc_get_leb128(s, &byte_length))
        return JS_EXCEPTION;
    if (bc_get_leb128(s, &max_byte_length))
        return JS_EXCEPTION;
    if (max_byte_length < byte_length)
        return JS_ThrowTypeError(ctx, "invalid array buffer");
    if (max_byte_length != UINT32_MAX) {
        max_byte_length_u64 = max_byte_length;
        pmax_byte_length = &max_byte_length_u64;
    }
    if (bc_get_u64(s, &u64))
        return JS_EXCEPTION;
    data_ptr = (uint8_t*)(uintptr_t)u64;
    if (!s->ctx->rt->sab_funcs.sab_valid_ptr
        || !s->ctx->rt->sab_funcs.sab_valid_ptr(s->ctx->rt->sab_funcs.sab_opaque,
            data_ptr, (size_t)byte_length, (size_t)max_byte_length)) {
        return JS_ThrowTypeError(s->ctx, "invalid shared array buffer pointer");
    }
    obj = js_array_buffer_constructor3(ctx, JS_UNDEFINED,
        byte_length, pmax_byte_length,
        JS_CLASS_SHARED_ARRAY_BUFFER,
        data_ptr,
        NULL, NULL, FALSE);
    if (JS_IsException(obj))
        goto fail;
    if (BC_add_object_ref(s, obj))
        goto fail;
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadDate(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSValue val, obj = JS_UNDEFINED;

    val = JS_ReadObjectRec(s);
    if (JS_IsException(val))
        goto fail;
    if (!JS_IsNumber(val)) {
        JS_ThrowTypeError(ctx, "Number tag expected for date");
        goto fail;
    }
    obj = JS_NewObjectProtoClass(ctx, ctx->class_proto[JS_CLASS_DATE],
        JS_CLASS_DATE);
    if (JS_IsException(obj))
        goto fail;
    if (BC_add_object_ref(s, obj))
        goto fail;
    JS_SetObjectData(ctx, obj, val);
    return obj;
fail:
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadObjectValue(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    JSValue val, obj = JS_UNDEFINED;

    val = JS_ReadObjectRec(s);
    if (JS_IsException(val))
        goto fail;
    obj = JS_ToObject(ctx, val);
    if (JS_IsException(obj))
        goto fail;
    if (BC_add_object_ref(s, obj))
        goto fail;
    JS_FreeValue(ctx, val);
    return obj;
fail:
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue JS_ReadObjectRec(BCReaderState* s)
{
    JSContext* ctx = s->ctx;
    uint8_t tag;
    JSValue obj = JS_UNDEFINED;

    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);

    if (bc_get_u8(s, &tag))
        return JS_EXCEPTION;

    bc_read_trace(s, "%s {\n", tag < countof(bc_tag_str) ? bc_tag_str[tag] : "invalid");

    switch (tag) {
    case BC_TAG_NULL:
        obj = JS_NULL;
        break;
    case BC_TAG_UNDEFINED:
        obj = JS_UNDEFINED;
        break;
    case BC_TAG_BOOL_FALSE:
    case BC_TAG_BOOL_TRUE:
        obj = JS_NewBool(ctx, tag - BC_TAG_BOOL_FALSE);
        break;
    case BC_TAG_INT32: {
        int32_t val;
        if (bc_get_sleb128(s, &val))
            return JS_EXCEPTION;
        bc_read_trace(s, "%d\n", val);
        obj = JS_NewInt32(ctx, val);
    } break;
    case BC_TAG_FLOAT64: {
        JSFloat64Union u;
        if (bc_get_u64(s, &u.u64))
            return JS_EXCEPTION;
        bc_read_trace(s, "%g\n", u.d);
        obj = __JS_NewFloat64(ctx, u.d);
    } break;
    case BC_TAG_STRING: {
        JSString* p;
        p = JS_ReadString(s);
        if (!p)
            return JS_EXCEPTION;
        obj = JS_MKPTR(JS_TAG_STRING, p);
    } break;
    case BC_TAG_FUNCTION_BYTECODE:
        if (!s->allow_bytecode)
            goto invalid_tag;
        obj = JS_ReadFunctionTag(s);
        break;
    case BC_TAG_MODULE:
        if (!s->allow_bytecode)
            goto invalid_tag;
        obj = JS_ReadModule(s);
        break;
    case BC_TAG_OBJECT:
        obj = JS_ReadObjectTag(s);
        break;
    case BC_TAG_ARRAY:
    case BC_TAG_TEMPLATE_OBJECT:
        obj = JS_ReadArray(s, tag);
        break;
    case BC_TAG_TYPED_ARRAY:
        obj = JS_ReadTypedArray(s);
        break;
    case BC_TAG_ARRAY_BUFFER:
        obj = JS_ReadArrayBuffer(s);
        break;
    case BC_TAG_SHARED_ARRAY_BUFFER:
        if (!s->allow_sab || !ctx->rt->sab_funcs.sab_dup)
            goto invalid_tag;
        obj = JS_ReadSharedArrayBuffer(s);
        break;
    case BC_TAG_DATE:
        obj = JS_ReadDate(s);
        break;
    case BC_TAG_OBJECT_VALUE:
        obj = JS_ReadObjectValue(s);
        break;
    case BC_TAG_BIG_INT:
        obj = JS_ReadBigInt(s);
        break;
    case BC_TAG_TRANSFERRED: {
        uint32_t xi;
        if (!s->xfer_fn)
            goto invalid_tag;
        if (bc_get_leb128(s, &xi))
            return JS_EXCEPTION;
        obj = s->xfer_fn(ctx, s->xfer_opaque, xi);
        if (JS_IsException(obj))
            return obj;
        if (BC_add_object_ref(s, obj)) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    } break;
    case BC_TAG_OBJECT_REFERENCE: {
        uint32_t val;
        if (!s->allow_reference)
            return JS_ThrowSyntaxError(ctx, "object references are not allowed");
        if (bc_get_leb128(s, &val))
            return JS_EXCEPTION;
        bc_read_trace(s, "%u\n", val);
        if (val >= s->objects_count || !s->objects[val]) {
            return JS_ThrowSyntaxError(ctx, "invalid object reference (%u >= %u)",
                val, s->objects_count);
        }
        obj = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, s->objects[val]));
    } break;
    default:
    invalid_tag:
        return JS_ThrowSyntaxError(ctx, "invalid tag (tag=%d pos=%u)",
            tag, (unsigned int)(s->ptr - s->buf_start));
    }
    bc_read_trace(s, "}\n");
    return obj;
}

static int JS_ReadObjectAtoms(BCReaderState* s)
{
    uint8_t v8;
    JSString* p;
    int i;
    JSAtom atom;

    if (bc_get_u8(s, &v8))
        return -1;
    if (v8 != BC_VERSION) {
        JS_ThrowSyntaxError(s->ctx, "invalid version (%d expected=%d)",
            v8, BC_VERSION);
        return -1;
    }
    if (bc_get_leb128(s, &s->idx_to_atom_count))
        return -1;
    if ((uint64_t)s->idx_to_atom_count > (uint64_t)(s->buf_end - s->ptr)) {
        JS_ThrowSyntaxError(s->ctx, "invalid atom table size (%u)",
            s->idx_to_atom_count);
        return s->error_state = -1;
    }

    bc_read_trace(s, "%d atom indexes {\n", s->idx_to_atom_count);

    if (s->idx_to_atom_count != 0) {
        s->idx_to_atom = js_mallocz(s->ctx, s->idx_to_atom_count * sizeof(s->idx_to_atom[0]));
        if (!s->idx_to_atom)
            return s->error_state = -1;
    }
    for (i = 0; i < s->idx_to_atom_count; i++) {
        p = JS_ReadString(s);
        if (!p)
            return -1;
        atom = JS_NewAtomStr(s->ctx, p);
        if (atom == JS_ATOM_NULL)
            return s->error_state = -1;
        s->idx_to_atom[i] = atom;
        if (s->is_rom_data && (atom != (i + s->first_atom)))
            s->is_rom_data = FALSE;
    }
    bc_read_trace(s, "}\n");
    return 0;
}

static void bc_reader_free(BCReaderState* s)
{
    int i;
    if (s->idx_to_atom) {
        for (i = 0; i < s->idx_to_atom_count; i++) {
            JS_FreeAtom(s->ctx, s->idx_to_atom[i]);
        }
        js_free(s->ctx, s->idx_to_atom);
    }
    if (s->objects) {
        for (i = 0; i < s->objects_count; i++) {
            if (s->objects[i])
                JS_FreeValue(s->ctx, JS_MKPTR(JS_TAG_OBJECT, s->objects[i]));
        }
        js_free(s->ctx, s->objects);
    }
}
