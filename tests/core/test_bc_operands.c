/*
 * Hostile operand coverage of the serialized-bytecode reader, one case per opcode operand class.
 * Reason: JS_ReadObject(JS_READ_OBJ_BYTECODE) is an untrusted-input boundary; the tailcall and switch
 * interpreters index var_refs/locals/args/cpool straight from operands, so every operand that selects a
 * slot, a stack depth or a function kind must be rejected at load (found by fuzz_bceval: make_var_ref_ref
 * var_refs[idx] heap overflow, atom_u16 operands were never range-checked).
 * Each case builds a one-function image: [pushes for n_pop] OP [operands] [drops for n_push] return.
 * In-range operands must read back; every hostile operand must be refused; accepted hostile images are
 * evaluated so a missing check is a sanitizer report, not only a wrong verdict.
 * Usage: test_bc_operands            all built-in cases
 *        test_bc_operands --corpus F...   compile F (script or module) -> write -> read must succeed
 *        test_bc_operands --emit-seeds DIR   write the fuzz_bceval seeds (tests/test-data.tsv, bceval-seeds)
 */
#include "dynajs.h"
#include "../../src/core/dyn-sat.h"
#include "dyna-libc.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-oomrt.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define NA 2
#define NV 2
#define NC 2
#define NP 1
#define NATOM_OK 1u
enum {
    A_JS_NULL_,
#define DEF(name, str) A_##name,
#include "dyna-atom.h"
#undef DEF
};
#define NATOM_BAD 0x7ffffff0u
#define SHORT_OPCODES 1

enum {
#define FMT(f) F_##f,
#include "dyna-opcode.h"
#undef FMT
};
enum {
#define DEF(id, size, n_pop, n_push, f) T_##id,
#define def(id, size, n_pop, n_push, f)
#include "dyna-opcode.h"
#undef def
#undef DEF
    T_COUNT_
};
enum {
#define DEF2(id, size, n_pop, n_push, f) T2_##id,
#include "dyna-opcode2.h"
#undef DEF2
    T2_COUNT_
};

typedef struct {
    const char* name;
    int size, n_pop, n_push, fmt;
} OpInfo;

static const OpInfo ops1[] = {
#define DEF(id, size, n_pop, n_push, f) { #id, size, n_pop, n_push, F_##f },
#define def(id, size, n_pop, n_push, f)
#include "dyna-opcode.h"
#undef def
#undef DEF
};
static const OpInfo ops2[] = {
#define DEF2(id, size, n_pop, n_push, f) { #id, size, n_pop, n_push, F_##f },
#include "dyna-opcode2.h"
#undef DEF2
};

static uint8_t buf[1 << 20];
static size_t n;
static int failures, cases, accepted_hostile;

static void put8(uint32_t v) { buf[n++] = (uint8_t)v; }
static void put16(uint32_t v)
{
    put8(v & 0xff);
    put8(v >> 8);
}
static void putleb(uint32_t v)
{
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        put8(v ? (b | 0x80) : b);
    } while (v);
}
static void putsleb(int32_t v)
{
    uint32_t z = (uint32_t)v;
    for (;;) {
        uint8_t b = z & 0x7f;
        z >>= 7;
        int done = ((z == 0 && !(b & 0x40)) || (z == 0xffffffff && (b & 0x40)));
        put8(done ? b : (b | 0x80));
        if (done)
            break;
    }
}

typedef struct {
    int kind;
    uint32_t scope_next_var0, scope_next_var1;
    uint8_t code[1024];
    int code_len;
    int child;
    int unnamed_vars;
    int stack_size;
    const uint8_t* big;
    int big_len;
} Img;

static void img_begin(Img* im, int kind)
{
    memset(im, 0, sizeof(*im));
    im->kind = kind;
    im->scope_next_var1 = 0;
}
static void c8(Img* im, uint32_t v) { im->code[im->code_len++] = (uint8_t)v; }
static void c16(Img* im, uint32_t v)
{
    c8(im, v & 0xff);
    c8(im, v >> 8);
}

static void emit_child(int kind)
{
    static const uint8_t bodies[4][8] = {
        { T_return_undef },
        { T_initial_yield, T_undefined, T_return_async },
        { T_undefined, T_return_async },
        { T_initial_yield, T_undefined, T_return_async },
    };
    static const int lens[4] = { 1, 3, 2, 3 };
    int i;
    put8(12);
    put16((uint32_t)kind << 4);
    put8(0);
    putleb(0);
    putleb(0);
    putleb(0);
    putleb(0);
    putleb(2);
    putleb(0);
    putleb(0);
    putleb(0);
    putleb((uint32_t)lens[kind]);
    putleb(0);
    for (i = 0; i < lens[kind]; i++)
        put8(bodies[kind][i]);
}

static void emit(const Img* im)
{
    int i;
    n = 0;
    put8(13);
    putleb(0);
    put8(12);
    put16((uint32_t)im->kind << 4);
    put8(0);
    putleb(0);
    putleb(NA);
    putleb(NV);
    putleb(0);
    putleb(im->stack_size ? (uint32_t)im->stack_size : 24);
    putleb(1);
    putleb(NC);
    putleb(NP);
    putleb((uint32_t)(im->big ? im->big_len : im->code_len));
    putleb(NA + NV);
    for (i = 0; i < NA + NV; i++) {
        int captured = (i == 0 || i == NA);
        uint32_t sn = i == NA ? im->scope_next_var0 : i == NA + 1 ? im->scope_next_var1 : 0;
        putleb(0);
        putleb(sn);
        putleb(0);
        put8(captured ? (1u << 6) : 0);
    }
    for (i = 0; i < NC; i++) {
        putleb(im->unnamed_vars ? 0 : (uint32_t)(i + 1) * 2);
        putleb(0);
        put16(4);
    }
    for (i = 0; i < im->code_len; i++)
        put8(im->code[i]);
    for (i = 0; im->big && i < im->big_len; i++)
        put8(im->big[i]);
    if (im->child) {
        emit_child(im->child - 1);
    } else {
        put8(5);
        putsleb(0);
    }
}

static int try_read(const uint8_t* b, size_t len, JSContext* ctx, JSValue* out)
{
    JSValue obj = JS_ReadObject(ctx, b, len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    *out = obj;
    return 1;
}

static int verdict(const Img* im)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue obj;
    int ok;
    emit(im);
    ok = try_read(buf, n, ctx, &obj);
    if (ok) {
        JS_FreeValue(ctx, obj);
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

static void settle(JSRuntime* rt, JSContext* ctx)
{
    JSContext* c1;
    int i, r;
    for (i = 0; i < 256; i++) {
        r = JS_ExecutePendingJob(rt, &c1);
        if (r == 0)
            break;
        if (r < 0)
            JS_FreeValue(c1, JS_GetException(c1));
    }
    (void)ctx;
}

static void drive(JSRuntime* rt, JSContext* ctx, JSValueConst v)
{
    static const char* const names[] = { "next", "next", "throw", "next", "return", "next" };
    unsigned i;
    settle(rt, ctx);
    if (!JS_IsObject(v))
        return;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        JSValue f = JS_GetPropertyStr(ctx, v, names[i]);
        if (JS_IsException(f)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return;
        }
        if (JS_IsFunction(ctx, f)) {
            JSValue arg = JS_NewInt32(ctx, (int)i);
            JSValue r = JS_Call(ctx, f, v, 1, (JSValueConst*)&arg);
            if (JS_IsException(r))
                JS_FreeValue(ctx, JS_GetException(ctx));
            else
                JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, f);
        settle(rt, ctx);
    }
}

static int run_hostile(const Img* im)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue obj;
    int accepted = 0;
    alarm(10);
    emit(im);
    if (try_read(buf, n, ctx, &obj)) {
        JSValue v = JS_EvalFunction(ctx, obj);
        accepted = 1;
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
        else {
            drive(rt, ctx, v);
            JS_FreeValue(ctx, v);
        }
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    alarm(0);
    return accepted;
}

static int eval_accepted(const Img* im, const char* what)
{
    pid_t pid = fork();
    int st = 0;
    if (pid == 0) {
        run_hostile(im);
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &st, 0) < 0)
        return -1;
    if (WIFSIGNALED(st))
        fprintf(stderr, "  accepted hostile image %s killed the interpreter: signal %d\n", what, WTERMSIG(st));
    else if (WEXITSTATUS(st) != 0)
        fprintf(stderr, "  accepted hostile image %s made the interpreter exit %d (sanitizer report above)\n", what, WEXITSTATUS(st));
    else
        return 0;
    return -1;
}

static void expect_runs(const char* what, const Img* im)
{
    cases++;
    if (!verdict(im)) {
        failures++;
        fprintf(stderr, "FAIL %s: rejected (want accept)\n", what);
    } else if (eval_accepted(im, what)) {
        failures++;
        fprintf(stderr, "FAIL %s: did not run cleanly\n", what);
    }
}

static void expect(const char* what, const Img* im, int want_accept)
{
    int got;
    cases++;
    got = verdict(im);
    if (got != want_accept) {
        failures++;
        fprintf(stderr, "FAIL %s: %s (want %s)\n", what,
            got ? "accepted" : "rejected", want_accept ? "accept" : "reject");
        if (got && !want_accept) {
            accepted_hostile++;
            eval_accepted(im, what);
        }
    }
}

static void prefix(Img* im, int pops)
{
    while (pops-- > 0)
        c8(im, T_undefined);
}

static void suffix(Img* im, int pushes)
{
    while (pushes-- > 0)
        c8(im, T_drop);
    if (im->kind != 0) {
        c8(im, T_undefined);
        c8(im, T_return_async);
    } else {
        c8(im, T_return_undef);
    }
}

typedef struct {
    int pos;
    int width;
    uint32_t val;
} Patch;

static void build(Img* im, int op, int ext_op2, int pops, int pushes, int size,
    const Patch* patches, int npatch, int kind)
{
    int i, base;
    img_begin(im, kind);
    if ((kind & 1) && op != T_initial_yield)
        c8(im, T_initial_yield);
    prefix(im, pops);
    base = im->code_len;
    if (ext_op2 >= 0) {
        c8(im, T_ext);
        c8(im, (uint32_t)ext_op2);
        for (i = 2; i < size; i++)
            c8(im, 0);
    } else {
        c8(im, (uint32_t)op);
        for (i = 1; i < size; i++)
            c8(im, 0);
    }
    for (i = 0; i < npatch; i++) {
        int p = base + patches[i].pos;
        uint32_t v = patches[i].val;
        int w = patches[i].width, k;
        for (k = 0; k < w; k++)
            im->code[p + k] = (uint8_t)(v >> (8 * k));
    }
    suffix(im, pushes);
}

static int pops_of(int op, const OpInfo* oi)
{
    int p = oi->n_pop;
    if (oi->fmt == F_npopx)
        p += op - T_call0;
    return p;
}

#define ONE(name, ...)                                         \
    do {                                                       \
        Patch pt[] = { __VA_ARGS__ };                          \
        build(&im, op, op2, pp, pu, oi->size, pt, (int)(sizeof(pt) / sizeof(pt[0])), 0); \
        expect(name, &im, 1);                                  \
    } while (0)
#define BAD(name, ...)                                         \
    do {                                                       \
        Patch pt[] = { __VA_ARGS__ };                          \
        build(&im, op, op2, pp, pu, oi->size, pt, (int)(sizeof(pt) / sizeof(pt[0])), 0); \
        expect(name, &im, 0);                                  \
    } while (0)

static void case_op(int op, int op2)
{
    const OpInfo* oi = op2 >= 0 ? &ops2[op2] : &ops1[op];
    int pp = op2 >= 0 ? oi->n_pop : pops_of(op, oi);
    int pu = oi->n_push;
    int o = op2 >= 0 ? 2 : 1;
    char nm[96];
    Img im;

    snprintf(nm, sizeof(nm), "%s%s", op2 >= 0 ? "ext." : "", oi->name);
#define NM(s) (snprintf(nm, sizeof(nm), "%s%s %s", op2 >= 0 ? "ext." : "", oi->name, s), nm)
    switch (oi->fmt) {
    case F_loc: {
        int is_close = op2 < 0 && op == T_close_loc;
        ONE(NM("loc=0"), { o, 2, 0 });
        if (is_close) {
            BAD(NM("close_loc of an uncaptured var"), { o, 2, 1 });
        } else {
            ONE(NM("loc=1"), { o, 2, 1 });
        }
        BAD(NM("loc=NV"), { o, 2, NV });
        BAD(NM("loc=0xffff"), { o, 2, 0xffff });
        break;
    }
    case F_loc8:
        ONE(NM("loc8=0"), { o, 1, 0 });
        BAD(NM("loc8=NV"), { o, 1, NV });
        BAD(NM("loc8=255"), { o, 1, 255 });
        break;
    case F_arg:
        ONE(NM("arg=0"), { o, 2, 0 });
        ONE(NM("arg=1"), { o, 2, 1 });
        BAD(NM("arg=NA"), { o, 2, NA });
        BAD(NM("arg=0xffff"), { o, 2, 0xffff });
        break;
    case F_var_ref:
        ONE(NM("var_ref=0"), { o, 2, 0 });
        ONE(NM("var_ref=NC-1"), { o, 2, NC - 1 });
        BAD(NM("var_ref=NC"), { o, 2, NC });
        BAD(NM("var_ref=0xffff"), { o, 2, 0xffff });
        break;
    case F_const8:
        if (op2 < 0 && op == T_fclosure8) {
            BAD(NM("cpool entry is not a function"), { o, 1, 0 });
        } else {
            ONE(NM("const8=0"), { o, 1, 0 });
        }
        BAD(NM("const8=NP"), { o, 1, NP });
        BAD(NM("const8=255"), { o, 1, 255 });
        break;
    case F_const:
        if (op2 < 0 && op == T_switch) {
            BAD(NM("switch cpool is not a table"), { o, 4, 0 });
        } else if (op2 < 0 && op == T_fclosure) {
            BAD(NM("cpool entry is not a function"), { o, 4, 0 });
        } else {
            ONE(NM("const=0"), { o, 4, 0 });
        }
        BAD(NM("const=NP"), { o, 4, NP });
        BAD(NM("const=0xffffffff"), { o, 4, 0xffffffffu });
        break;
    case F_none_loc: {
        int idx = ops1[op].name[strlen(ops1[op].name) - 1] - '0';
        Img im2;
        build(&im2, op, -1, pp, pu, 1, NULL, 0, 0);
        expect(NM("implicit loc"), &im2, idx < NV);
        break;
    }
    case F_none_arg: {
        int idx = ops1[op].name[strlen(ops1[op].name) - 1] - '0';
        Img im2;
        build(&im2, op, -1, pp, pu, 1, NULL, 0, 0);
        expect(NM("implicit arg"), &im2, idx < NA);
        break;
    }
    case F_none_var_ref: {
        int idx = ops1[op].name[strlen(ops1[op].name) - 1] - '0';
        Img im2;
        build(&im2, op, -1, pp, pu, 1, NULL, 0, 0);
        expect(NM("implicit var_ref"), &im2, idx < NC);
        break;
    }
    case F_atom:
        if (op2 >= 0) {
            ONE(NM("atom ok"), { 2, 4, NATOM_OK });
            BAD(NM("atom out of table"), { 2, 4, NATOM_BAD });
        } else {
            ONE(NM("atom ok"), { 1, 4, NATOM_OK });
            BAD(NM("atom out of table"), { 1, 4, NATOM_BAD });
        }
        break;
    case F_atom_u8:
        if (op == T_define_class || op == T_define_class_computed) {
            Img i2;
            int k;
            for (k = 0; k < 2; k++) {
                img_begin(&i2, 0);
                i2.child = 1;
                if (op == T_define_class_computed)
                    c8(&i2, T_push_empty_string);
                c8(&i2, T_undefined);
                c8(&i2, T_push_const);
                for (o = 0; o < 4; o++)
                    c8(&i2, 0);
                c8(&i2, (uint32_t)op);
                c8(&i2, k ? NATOM_BAD & 0xff : NATOM_OK);
                c8(&i2, k ? (NATOM_BAD >> 8) & 0xff : 0);
                c8(&i2, k ? (NATOM_BAD >> 16) & 0xff : 0);
                c8(&i2, k ? NATOM_BAD >> 24 : 0);
                c8(&i2, 0);
                c8(&i2, T_drop);
                c8(&i2, T_drop);
                if (op == T_define_class_computed)
                    c8(&i2, T_drop);
                c8(&i2, T_return_undef);
                expect(NM(k ? "atom out of table" : "atom ok"), &i2, !k);
            }
            break;
        }
        ONE(NM("atom ok"), { 1, 4, NATOM_OK });
        BAD(NM("atom out of table"), { 1, 4, NATOM_BAD });
        break;
    case F_atom_u16:
        if (op == T_make_loc_ref) {
            ONE(NM("loc 0 (captured)"), { 1, 4, NATOM_OK }, { 5, 2, 0 });
            BAD(NM("loc 1 (not captured)"), { 1, 4, NATOM_OK }, { 5, 2, 1 });
            BAD(NM("loc NV"), { 1, 4, NATOM_OK }, { 5, 2, NV });
            BAD(NM("loc 0xffff"), { 1, 4, NATOM_OK }, { 5, 2, 0xffff });
        } else if (op == T_make_arg_ref) {
            ONE(NM("arg 0 (captured)"), { 1, 4, NATOM_OK }, { 5, 2, 0 });
            BAD(NM("arg 1 (not captured)"), { 1, 4, NATOM_OK }, { 5, 2, 1 });
            BAD(NM("arg NA"), { 1, 4, NATOM_OK }, { 5, 2, NA });
            BAD(NM("arg 0xffff"), { 1, 4, NATOM_OK }, { 5, 2, 0xffff });
        } else if (op == T_get_loc_field) {
            ONE(NM("loc 0"), { 1, 4, NATOM_OK }, { 5, 2, 0 });
            ONE(NM("loc NV-1"), { 1, 4, NATOM_OK }, { 5, 2, NV - 1 });
            BAD(NM("loc NV"), { 1, 4, NATOM_OK }, { 5, 2, NV });
            BAD(NM("loc 0xffff"), { 1, 4, NATOM_OK }, { 5, 2, 0xffff });
        } else if (op == T_get_arg_field) {
            ONE(NM("arg 0"), { 1, 4, NATOM_OK }, { 5, 2, 0 });
            ONE(NM("arg NA-1"), { 1, 4, NATOM_OK }, { 5, 2, NA - 1 });
            BAD(NM("arg NA"), { 1, 4, NATOM_OK }, { 5, 2, NA });
            BAD(NM("arg 0xffff"), { 1, 4, NATOM_OK }, { 5, 2, 0xffff });
        } else {
            ONE(NM("var_ref 0"), { 1, 4, NATOM_OK }, { 5, 2, 0 });
            ONE(NM("var_ref NC-1"), { 1, 4, NATOM_OK }, { 5, 2, NC - 1 });
            BAD(NM("var_ref NC"), { 1, 4, NATOM_OK }, { 5, 2, NC });
            BAD(NM("var_ref 0xffff"), { 1, 4, NATOM_OK }, { 5, 2, 0xffff });
        }
        BAD(NM("atom out of table"), { 1, 4, NATOM_BAD }, { 5, 2, 0 });
        break;
    case F_u8:
        if (op == T_special_object) {
            int k;
            for (k = 0; k <= 6; k++)
                ONE(NM("special_object kind"), { 1, 1, (uint32_t)k });
            BAD(NM("special_object 7"), { 1, 1, 7 });
            BAD(NM("special_object 255"), { 1, 1, 255 });
        } else if (op == T_for_of_next) {
            static const int offsets[] = { 0, 1, 1, 255 };
            static const int above[] = { 0, 1, 0, 0 };
            int k, j;
            for (k = 0; k < 4; k++) {
                Img i2;
                img_begin(&i2, 0);
                c8(&i2, T_array_from);
                c16(&i2, 0);
                c8(&i2, T_for_of_start);
                for (j = 0; j < above[k]; j++)
                    c8(&i2, T_undefined);
                c8(&i2, T_for_of_next);
                c8(&i2, (uint32_t)offsets[k]);
                c8(&i2, T_return);
                snprintf(nm, sizeof(nm), "for_of_next offset %d with %d values above the record", offsets[k], above[k]);
                expect(nm, &i2, offsets[k] == above[k]);
            }
        } else if (op == T_copy_data_properties) {
            Img i2;
            ONE(NM("mask 0x24: depths 1,2,3"), { 1, 1, 0x24 | 0x00 });
            BAD(NM("mask: target depth 8"), { 1, 1, 0xe0 });
            BAD(NM("mask: source depth 8"), { 1, 1, 0x1c });
            BAD(NM("mask: all depths 8"), { 1, 1, 0xfc });
            build(&i2, op, -1, 8, pu, 2, (Patch[]) { { 1, 1, 0xfc } }, 1, 0);
            expect(NM("mask all depths 8, depth 8"), &i2, 1);
        }
        break;
    case F_npop_u16:
        ONE(NM("eval scope 0"), { 3, 2, 0 });
        ONE(NM("eval scope NV+1"), { 3, 2, NV + 1 });
        BAD(NM("eval scope NV+2"), { 3, 2, NV + 2 });
        BAD(NM("eval scope 0xffff"), { 3, 2, 0xffff });
        break;
    case F_u16:
        if (op == T_apply_eval) {
            ONE(NM("apply_eval scope 0"), { 1, 2, 0 });
            ONE(NM("apply_eval scope NV+1"), { 1, 2, NV + 1 });
            BAD(NM("apply_eval scope NV+2"), { 1, 2, NV + 2 });
            BAD(NM("apply_eval scope 0xffff"), { 1, 2, 0xffff });
        } else {
            ONE(NM("u16=0"), { 1, 2, 0 });
        }
        break;
    case F_label:
    case F_label8:
    case F_label16: {
        int w = oi->fmt == F_label ? 4 : oi->fmt == F_label8 ? 1 : 2;
        uint32_t next = (uint32_t)oi->size - 1;
        if (op == T_goto || op == T_goto8 || op == T_goto16 || op == T_if_true || op == T_if_false || op == T_if_true8 || op == T_if_false8 || (op >= T_lt_if_false && op <= T_strict_neq_if_true) || op == T_if_not_nullish || op == T_get_length_lt_if_false)
            ONE(NM("branch to next insn"), { 1, w, next });
        BAD(NM("branch into operand"), { 1, w, 0 });
        BAD(NM("branch far forward"), { 1, w, w == 4 ? 0x7ffffff0u : w == 2 ? 0x7ff0u : 0x70u });
        BAD(NM("branch far back"), { 1, w, w == 4 ? 0x80000010u : w == 2 ? 0x8010u : 0x90u });
        break;
    }
    case F_label_u16:
        ONE(NM("loc 0"), { 1, 4, (uint32_t)oi->size - 1 }, { 5, 2, 0 });
        BAD(NM("loc NV"), { 1, 4, (uint32_t)oi->size - 1 }, { 5, 2, NV });
        BAD(NM("branch into operand"), { 1, 4, 0 }, { 5, 2, 0 });
        BAD(NM("branch far"), { 1, 4, 0x7ffffff0u }, { 5, 2, 0 });
        break;
    case F_atom_label_u8:
        BAD(NM("branch into operand"), { 1, 4, NATOM_OK }, { 5, 4, 0 });
        BAD(NM("branch far"), { 1, 4, NATOM_OK }, { 5, 4, 0x7ffffff0u });
        BAD(NM("atom out of table"), { 1, 4, NATOM_BAD }, { 5, 4, (uint32_t)oi->size - 5 });
        break;
    case F_loc2:
        if (op2 == T2_using_add || op2 == T2_using_dispose) {
            uint32_t v;
            for (v = 0; v <= 0xffff; v = v < 64 ? v + 1 : v < 0x100 ? 0x100 : v < 0xffff ? 0xffff : 0x10000) {
                int ok = op2 == T2_using_add ? v <= 2
                                             : v == 0 || v == 2 || v == 4 || v == 6 || v == 8 || v == 12 || v == 18 || v == 20;
                Patch pt[] = { { 2, 2, v }, { 4, 2, 0 } };
                char what[96];
                snprintf(what, sizeof(what), "ext.%s operand %u", oi->name, (unsigned)v);
                build(&im, op, op2, pp, pu, oi->size, pt, 2, 0);
                expect(what, &im, ok);
            }
            BAD(NM("reserved word set"), { 2, 2, 0 }, { 4, 2, 1 });
            BAD(NM("reserved word 0xffff"), { 2, 2, 0 }, { 4, 2, 0xffff });
        } else {
            int off = op2 >= 0 ? 2 : 1;
            ONE(NM("locs 0,1"), { off, 2, 0 }, { off + 2, 2, 1 });
            BAD(NM("first loc NV"), { off, 2, NV }, { off + 2, 2, 0 });
            BAD(NM("second loc NV"), { off, 2, 0 }, { off + 2, 2, NV });
            BAD(NM("locs 0xffff"), { off, 2, 0xffff }, { off + 2, 2, 0xffff });
        }
        break;
    case F_label_const8:
        BAD(NM("const8=NP"), { 2, 4, 5 }, { 6, 1, NP });
        BAD(NM("const8=255"), { 2, 4, 5 }, { 6, 1, 255 });
        BAD(NM("branch into operand"), { 2, 4, 0 }, { 6, 1, 0 });
        BAD(NM("branch far"), { 2, 4, 0x7ffffff0u }, { 6, 1, 0 });
        break;
    case F_label_var_ref_atom:
        BAD(NM("var_ref=NC"), { 2, 4, 10 }, { 6, 2, NC }, { 8, 4, NATOM_OK });
        BAD(NM("var_ref=0xffff"), { 2, 4, 10 }, { 6, 2, 0xffff }, { 8, 4, NATOM_OK });
        BAD(NM("atom out of table"), { 2, 4, 10 }, { 6, 2, 0 }, { 8, 4, NATOM_BAD });
        BAD(NM("branch into operand"), { 2, 4, 0 }, { 6, 2, 0 }, { 8, 4, NATOM_OK });
        break;
    case F_label_loc2:
        ONE(NM("locs 0,1"), { 2, 4, 8 }, { 6, 2, 0 }, { 8, 2, 1 });
        BAD(NM("first loc NV"), { 2, 4, 8 }, { 6, 2, NV }, { 8, 2, 0 });
        BAD(NM("second loc NV"), { 2, 4, 8 }, { 6, 2, 0 }, { 8, 2, NV });
        BAD(NM("branch into operand"), { 2, 4, 0 }, { 6, 2, 0 }, { 8, 2, 1 });
        BAD(NM("branch far"), { 2, 4, 0x7ffffff0u }, { 6, 2, 0 }, { 8, 2, 1 });
        break;
    case F_label_loc_arg:
        ONE(NM("loc 0, arg 1"), { 2, 4, 8 }, { 6, 2, 0 }, { 8, 2, 1 });
        BAD(NM("loc NV"), { 2, 4, 8 }, { 6, 2, NV }, { 8, 2, 0 });
        BAD(NM("arg NA"), { 2, 4, 8 }, { 6, 2, 0 }, { 8, 2, NA });
        BAD(NM("branch into operand"), { 2, 4, 0 }, { 6, 2, 0 }, { 8, 2, 1 });
        BAD(NM("branch far"), { 2, 4, 0x7ffffff0u }, { 6, 2, 0 }, { 8, 2, 1 });
        break;
    case F_label_loc_i32: {
        int off = op2 >= 0 ? 2 : 1;
        ONE(NM("loc 0, imm 42"), { off, 4, 10 }, { off + 4, 2, 0 }, { off + 6, 4, 42 });
        BAD(NM("loc NV"), { off, 4, 10 }, { off + 4, 2, NV }, { off + 6, 4, 42 });
        BAD(NM("branch into operand"), { off, 4, 0 }, { off + 4, 2, 0 }, { off + 6, 4, 42 });
        BAD(NM("branch far"), { off, 4, 0x7ffffff0u }, { off + 4, 2, 0 }, { off + 6, 4, 42 });
        break;
    }
    case F_atom_loc:
        ONE(NM("var 0"), { 2, 4, NATOM_OK }, { 6, 1, 0 }, { 7, 2, 0 });
        ONE(NM("arg 1"), { 2, 4, NATOM_OK }, { 6, 1, 2 }, { 7, 2, 1 });
        ONE(NM("immediate"), { 2, 4, NATOM_OK }, { 6, 1, 3 }, { 7, 2, 0xffff });
        BAD(NM("var NV"), { 2, 4, NATOM_OK }, { 6, 1, 0 }, { 7, 2, NV });
        BAD(NM("checked var NV"), { 2, 4, NATOM_OK }, { 6, 1, 1 }, { 7, 2, NV });
        BAD(NM("arg NA"), { 2, 4, NATOM_OK }, { 6, 1, 2 }, { 7, 2, NA });
        BAD(NM("form 4"), { 2, 4, NATOM_OK }, { 6, 1, 4 }, { 7, 2, 0 });
        BAD(NM("atom out of table"), { 2, 4, NATOM_BAD }, { 6, 1, 0 }, { 7, 2, 0 });
        break;
    case F_atom_i8:
        ONE(NM("imm8"), { 2, 4, NATOM_OK }, { 6, 1, 0 }, { 7, 1, 200 });
        ONE(NM("cpool 0"), { 2, 4, NATOM_OK }, { 6, 1, 1 }, { 7, 1, 0 });
        BAD(NM("cpool NP"), { 2, 4, NATOM_OK }, { 6, 1, 1 }, { 7, 1, NP });
        BAD(NM("form 2"), { 2, 4, NATOM_OK }, { 6, 1, 2 }, { 7, 1, 0 });
        BAD(NM("atom out of table"), { 2, 4, NATOM_BAD }, { 6, 1, 0 }, { 7, 1, 0 });
        break;
    case F_atom_const:
        ONE(NM("cpool 0"), { 2, 4, NATOM_OK }, { 6, 4, 0 });
        BAD(NM("cpool NP"), { 2, 4, NATOM_OK }, { 6, 4, NP });
        BAD(NM("cpool 0xffffffff"), { 2, 4, NATOM_OK }, { 6, 4, 0xffffffffu });
        BAD(NM("atom out of table"), { 2, 4, NATOM_BAD }, { 6, 4, 0 });
        break;
    default:
        break;
    }
    (void)nm;
}

static int resume_ok(int op, int kind)
{
    switch (op) {
    case T_await:
        return (kind & 2) != 0;
    case T_yield:
    case T_yield_star:
    case T_initial_yield:
        return (kind & 1) != 0;
    case T_async_yield_star:
        return kind == 3;
    case T_return_async:
        return kind != 0;
    case T_return:
    case T_tail_call:
    case T_tail_call_method:
        return kind == 0;
    case T_return_undef:
        return (kind & 1) == 0;
    default:
        return 1;
    }
}

static void case_kinds(void)
{
    static const int rops[] = { T_await, T_yield, T_yield_star, T_async_yield_star, T_initial_yield, T_return_async,
        T_return, T_return_undef, T_tail_call, T_tail_call_method };
    unsigned i;
    int kind;
    for (i = 0; i < sizeof(rops) / sizeof(rops[0]); i++) {
        for (kind = 0; kind < 4; kind++) {
            Img im;
            char nm[96];
            const OpInfo* oi = &ops1[rops[i]];
            int pp = oi->n_pop, pu = oi->n_push;
            build(&im, rops[i], -1, pp, pu, oi->size, NULL, 0, kind);
            if (rops[i] == T_return_async && kind != 0) {
                img_begin(&im, kind);
                if (kind & 1)
                    c8(&im, T_initial_yield);
                c8(&im, T_undefined);
                c8(&im, T_return_async);
                c8(&im, T_undefined);
                c8(&im, T_return_async);
            }
            snprintf(nm, sizeof(nm), "%s in func_kind %d", oi->name, kind);
            expect(nm, &im, resume_ok(rops[i], kind));
        }
    }
}

static void end_insn(Img* im, int kind)
{
    if (kind != 0) {
        c8(im, T_undefined);
        c8(im, T_return_async);
    } else {
        c8(im, T_return_undef);
    }
}

static void case_terminator(void)
{
    int kind;
    for (kind = 0; kind < 4; kind++) {
        Img im;
        char nm[96];
        int len = kind != 0 ? 2 : 1;

        img_begin(&im, kind);
        end_insn(&im, kind);
        c8(&im, T_nop);
        snprintf(nm, sizeof(nm), "func_kind %d: last instruction nop", kind);
        expect(nm, &im, 0);

        img_begin(&im, kind);
        end_insn(&im, kind);
        c8(&im, T_undefined);
        c8(&im, T_drop);
        snprintf(nm, sizeof(nm), "func_kind %d: last instruction drop", kind);
        expect(nm, &im, 0);

        img_begin(&im, kind);
        end_insn(&im, kind);
        c8(&im, T_ext);
        c8(&im, T2_using_new);
        snprintf(nm, sizeof(nm), "func_kind %d: last instruction is an ext opcode", kind);
        expect(nm, &im, 0);

        img_begin(&im, kind);
        c8(&im, T_undefined);
        c8(&im, T_throw);
        snprintf(nm, sizeof(nm), "func_kind %d: last instruction throw", kind);
        expect_runs(nm, &im);

        img_begin(&im, kind);
        if (kind & 1)
            c8(&im, T_initial_yield);
        c8(&im, T_goto8);
        c8(&im, (uint32_t)(len + 1));
        end_insn(&im, kind);
        c8(&im, T_goto8);
        c8(&im, (uint32_t)(-(len + 1)));
        snprintf(nm, sizeof(nm), "func_kind %d: last instruction is a backward goto", kind);
        expect_runs(nm, &im);

        if (kind != 0) {
            img_begin(&im, kind);
            c8(&im, T_undefined);
            c8(&im, T_return);
            end_insn(&im, kind);
            snprintf(nm, sizeof(nm), "func_kind %d: return before the final return_async", kind);
            expect(nm, &im, 0);
        }
    }
}

static void using_op(Img* im, int op2, uint32_t flags)
{
    c8(im, T_ext);
    c8(im, (uint32_t)op2);
    c16(im, flags);
    c16(im, 0);
}

static void cap_with_resource(Img* im)
{
    c8(im, T_ext);
    c8(im, T2_using_new);
    c8(im, T_dup);
    c8(im, T_null);
    using_op(im, T2_using_add, 2);
    c8(im, T_drop);
}

static void dispose_modes(Img* im, const uint32_t* modes, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        c8(im, T_dup);
        c8(im, T_undefined);
        using_op(im, T2_using_dispose, modes[i]);
        c8(im, T_drop);
    }
}

static void img_modes(Img* im, const uint32_t* modes, int count)
{
    img_begin(im, 0);
    cap_with_resource(im);
    dispose_modes(im, modes, count);
    c8(im, T_drop);
    c8(im, T_return_undef);
}

static void img_user_stack(Img* im)
{
    img_begin(im, 0);
    c8(im, T_ext);
    c8(im, T2_using_new);
    c8(im, T_get_field);
    c16(im, A_constructor);
    c16(im, 0);
    c8(im, T_dup);
    c8(im, T_call_constructor);
    c16(im, 0);
}

static const uint32_t modes_compiler_order[] = { 4, 8, 12, 18, 8, 20 };
static const uint32_t modes_step_after_all[] = { 4, 0, 8, 8 };
static const uint32_t modes_step_after_finish[] = { 4, 20, 8, 12, 20 };
static const uint32_t modes_step_without_begin[] = { 8, 8, 12, 20, 8 };
static const uint32_t modes_begin_twice[] = { 4, 4, 8, 4, 0, 4, 8 };

static JSValue run_image(JSContext* ctx, const Img* im)
{
    JSValue obj;
    emit(im);
    if (!try_read(buf, n, ctx, &obj))
        return JS_ThrowInternalError(ctx, "image rejected by the reader");
    return JS_EvalFunction(ctx, obj);
}

static void check_throws(JSContext* ctx, JSValue v, const char* what)
{
    cases++;
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    failures++;
    fprintf(stderr, "FAIL %s: did not throw\n", what);
    JS_FreeValue(ctx, v);
}

static void case_using_isolation(void)
{
    static const char* const methods[] = { "use", "adopt", "defer", "move" };
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue cap, fn, v, arg = JS_UNDEFINED;
    unsigned i;
    Img im;

    img_begin(&im, 0);
    c8(&im, T_ext);
    c8(&im, T2_using_new);
    c8(&im, T_return);
    cap = run_image(ctx, &im);
    cases++;
    if (!JS_IsObject(cap)) {
        failures++;
        fprintf(stderr, "FAIL the using capability image did not return an object\n");
        JS_FreeValue(ctx, JS_GetException(ctx));
        goto out;
    }
    for (i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        fn = JS_GetPropertyStr(ctx, cap, methods[i]);
        check_throws(ctx, JS_Call(ctx, fn, cap, 1, &arg), methods[i]);
        JS_FreeValue(ctx, fn);
    }
    check_throws(ctx, JS_GetPropertyStr(ctx, cap, "disposed"), "disposed getter on the capability");
    fn = JS_GetPropertyStr(ctx, cap, "disposeAsync");
    v = JS_Call(ctx, fn, cap, 0, NULL);
    cases++;
    if (JS_IsException(v) || JS_PromiseState(ctx, v) != JS_PROMISE_REJECTED) {
        failures++;
        fprintf(stderr, "FAIL disposeAsync on the capability did not reject\n");
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, fn);

    img_user_stack(&im);
    c8(&im, T_dup);
    c8(&im, T_null);
    using_op(&im, T2_using_add, 2);
    c8(&im, T_return);
    check_throws(ctx, run_image(ctx, &im), "using_add on a script's AsyncDisposableStack");

    img_user_stack(&im);
    c8(&im, T_dup);
    c8(&im, T_undefined);
    using_op(&im, T2_using_dispose, 8);
    c8(&im, T_return);
    v = run_image(ctx, &im);
    cases++;
    if (!JS_IsBool(v) || JS_ToBool(ctx, v)) {
        failures++;
        fprintf(stderr, "FAIL using_dispose step on a script's AsyncDisposableStack must report no work\n");
        if (JS_IsException(v))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, v);
out:
    JS_FreeValue(ctx, cap);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void img_async_return_with_var_ref(Img* im)
{
    img_begin(im, 2);
    c8(im, T_make_loc_ref);
    c16(im, NATOM_OK);
    c16(im, 0);
    c16(im, 0);
    c8(im, T_return_undef);
    end_insn(im, 2);
}

static void case_async_return(void)
{
    Img im;
    img_async_return_with_var_ref(&im);
    expect_runs("return_undef in an async function with a live local reference", &im);
}

static void case_using_modes(void)
{
    static const struct {
        const char* what;
        const uint32_t* modes;
        int count;
    } t[] = {
        { "dispose modes in compiler order", modes_compiler_order, 6 },
        { "step after dispose-all", modes_step_after_all, 4 },
        { "step after finish", modes_step_after_finish, 5 },
        { "step without begin", modes_step_without_begin, 5 },
        { "begin repeated", modes_begin_twice, 7 },
    };
    unsigned i;
    Img im;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        img_modes(&im, t[i].modes, t[i].count);
        expect_runs(t[i].what, &im);
    }
}

static void case_scope_next(void)
{
    Img im;
    static const struct {
        uint32_t v0, v1;
        int start;
        int ok;
        const char* what;
    } t[] = {
        { 0, 0, 1, 1, "eval scope chain ends at -1" },
        { 0, 0xffffffffu, 1, 1, "eval scope chain ends at arg-scope end (-2)" },
        { 0, 1, 1, 1, "eval scope var1 -> var0" },
        { 2, 0, 0, 1, "eval scope var0 -> var1 (forward chain as the compiler emits)" },
        { 1, 0, 1, 1, "self loop on a var no eval scope reaches (compiler output)" },
        { 0, 2, 1, 0, "eval scope reaches a self loop" },
        { 2, 1, 0, 0, "eval scope reaches a two-node cycle" },
        { 0, 3, 1, 0, "scope_next beyond var_count" },
        { 0, 0xfffffffeu, 1, 0, "scope_next below -2" },
        { 0x7fffffff, 0, 1, 0, "scope_next huge" },
    };
    unsigned i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        img_begin(&im, 0);
        c8(&im, T_undefined);
        c8(&im, T_eval);
        c16(&im, 0);
        c16(&im, (uint32_t)(t[i].start + 2));
        c8(&im, T_drop);
        c8(&im, T_return_undef);
        im.scope_next_var0 = t[i].v0;
        im.scope_next_var1 = t[i].v1;
        expect(t[i].what, &im, t[i].ok);
    }
}

static const uint8_t repro_make_var_ref_ref[] = {
  0x0d, 0x02, 0x0c, 0x3c, 0x73, 0x65, 0x65, 0x64, 0x3e, 0x02, 0x61, 0x0d,
  0x0e, 0x00, 0x01, 0x00, 0x00, 0x94, 0x04, 0x00, 0x00, 0x00, 0x0c, 0x20,
  0x06, 0x01, 0xae, 0x01, 0x00, 0x00, 0x00, 0x09, 0x00, 0x01, 0x00, 0x08,
  0x00, 0x94, 0x04, 0x00, 0x1e, 0x65, 0x78, 0x63, 0x98, 0x9e, 0x91, 0x94,
  0x65, 0x2f, 0x92, 0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c,
  0x00, 0x00, 0x00, 0x00
};


static void c32(Img* im, uint32_t v)
{
    c16(im, v & 0xffff);
    c16(im, v >> 16);
}

static void op0(Img* im, int op) { c8(im, (uint32_t)op); }

static int jump(Img* im, int op)
{
    int at;
    c8(im, (uint32_t)op);
    at = im->code_len;
    c32(im, 0);
    return at;
}

static void land(Img* im, int at)
{
    uint32_t v = (uint32_t)(im->code_len - at);
    int k;
    for (k = 0; k < 4; k++)
        im->code[at + k] = (uint8_t)(v >> (8 * k));
}

static void jump_to(Img* im, int op, int target)
{
    c8(im, (uint32_t)op);
    c32(im, (uint32_t)(target - im->code_len));
}

static void done_kind(Img* im)
{
    if (im->kind)
        op0(im, T_return_async);
    else
        op0(im, T_return);
}

static void und_done(Img* im)
{
    op0(im, T_undefined);
    done_kind(im);
}

static void pconst0(Img* im)
{
    c8(im, T_push_const);
    c32(im, 0);
}

static void pi32(Img* im, uint32_t v)
{
    c8(im, T_push_i32);
    c32(im, v);
}

static void defclass(Img* im, uint32_t flags)
{
    c8(im, T_define_class);
    c32(im, NATOM_OK);
    c8(im, flags);
}

static void case_generator_state(void)
{
    static const int kinds[] = { 1, 3 };
    unsigned k;
    for (k = 0; k < 2; k++) {
        int kd = kinds[k], at, at2, top;
        Img im;
        char nm[96];
#define GEN(s) (snprintf(nm, sizeof(nm), "func_kind %d: %s", kd, s), nm)
        img_begin(&im, kd);
        und_done(&im);
        expect(GEN("no initial_yield"), &im, 0);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        op0(&im, T_yield);
        op0(&im, T_drop);
        op0(&im, T_drop);
        op0(&im, T_initial_yield);
        und_done(&im);
        expect(GEN("yield before initial_yield"), &im, 0);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        op0(&im, T_yield_star);
        op0(&im, T_drop);
        op0(&im, T_drop);
        und_done(&im);
        expect(GEN("yield_star without initial_yield"), &im, 0);

        if (kd == 3) {
            img_begin(&im, kd);
            op0(&im, T_undefined);
            op0(&im, T_await);
            op0(&im, T_drop);
            op0(&im, T_initial_yield);
            und_done(&im);
            expect(GEN("await before initial_yield"), &im, 0);
        }

        img_begin(&im, kd);
        op0(&im, T_initial_yield);
        op0(&im, T_initial_yield);
        und_done(&im);
        expect(GEN("two initial_yield"), &im, 0);

        img_begin(&im, kd);
        top = im.code_len;
        op0(&im, T_initial_yield);
        jump_to(&im, T_goto, top);
        expect(GEN("initial_yield in a loop"), &im, 0);

        img_begin(&im, kd);
        at = jump(&im, T_catch);
        op0(&im, T_initial_yield);
        op0(&im, T_drop);
        und_done(&im);
        land(&im, at);
        done_kind(&im);
        expect(GEN("initial_yield inside try"), &im, 0);

        img_begin(&im, kd);
        at = jump(&im, T_gosub);
        und_done(&im);
        land(&im, at);
        op0(&im, T_initial_yield);
        op0(&im, T_ret);
        expect(GEN("initial_yield inside finally"), &im, 0);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        at = jump(&im, T_if_true);
        op0(&im, T_initial_yield);
        land(&im, at);
        und_done(&im);
        expect(GEN("initial_yield on one path only"), &im, 0);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        at = jump(&im, T_if_true);
        op0(&im, T_initial_yield);
        und_done(&im);
        land(&im, at);
        op0(&im, T_initial_yield);
        und_done(&im);
        expect_runs(GEN("initial_yield on both branches"), &im);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        op0(&im, T_drop);
        op0(&im, T_initial_yield);
        und_done(&im);
        expect_runs(GEN("prologue then initial_yield"), &im);

        img_begin(&im, kd);
        op0(&im, T_undefined);
        op0(&im, T_throw);
        expect_runs(GEN("prologue throws, no initial_yield"), &im);

        img_begin(&im, kd);
        op0(&im, T_initial_yield);
        pi32(&im, 1);
        op0(&im, T_yield);
        op0(&im, T_drop);
        op0(&im, T_drop);
        at2 = jump(&im, T_catch);
        pi32(&im, 2);
        op0(&im, T_yield);
        op0(&im, T_nip);
        op0(&im, T_nip);
        done_kind(&im);
        land(&im, at2);
        done_kind(&im);
        expect_runs(GEN("yields after initial_yield, inside try"), &im);
#undef GEN
    }
}

static void case_ret_values(void)
{
    Img im;
    int at, at2;
    img_begin(&im, 0);
    pi32(&im, 7);
    op0(&im, T_ret);
    c8(&im, T_push_i32);
    c8(&im, T_get_loc);
    c16(&im, 0xffff);
    c8(&im, T_return_undef);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("ret: integer from push_i32 as jump target", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_ret);
    expect("ret: ordinary value", &im, 0);

    img_begin(&im, 0);
    at = jump(&im, T_gosub);
    op0(&im, T_return_undef);
    land(&im, at);
    op0(&im, T_ret);
    expect_runs("ret: after gosub", &im);

    img_begin(&im, 0);
    at = jump(&im, T_gosub);
    at2 = jump(&im, T_gosub);
    op0(&im, T_return_undef);
    land(&im, at);
    land(&im, at2);
    op0(&im, T_ret);
    expect_runs("ret: one finally from two gosub sites", &im);

    {
        static const int movers[] = { T_dup, T_inc, T_neg, T_typeof, T_return, T_throw };
        unsigned i;
        for (i = 0; i < sizeof(movers) / sizeof(movers[0]); i++) {
            char nm[96];
            img_begin(&im, 0);
            at = jump(&im, T_gosub);
            op0(&im, T_return_undef);
            land(&im, at);
            op0(&im, movers[i]);
            if (movers[i] == T_dup)
                op0(&im, T_drop);
            if (movers[i] != T_return && movers[i] != T_throw)
                op0(&im, T_ret);
            snprintf(nm, sizeof(nm), "ret: return address consumed by %s", ops1[movers[i]].name);
            expect(nm, &im, 0);
        }
    }

    img_begin(&im, 0);
    op0(&im, T_undefined);
    at = jump(&im, T_gosub);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    land(&im, at);
    op0(&im, T_swap);
    op0(&im, T_ret);
    expect("ret: return address moved by swap", &im, 0);

    img_begin(&im, 0);
    at = jump(&im, T_gosub);
    op0(&im, T_return_undef);
    land(&im, at);
    c8(&im, T_put_loc);
    c16(&im, 0);
    c8(&im, T_get_loc);
    c16(&im, 0);
    op0(&im, T_ret);
    expect("ret: return address stored in a local", &im, 0);
}

static void case_define_class(void)
{
    Img im;
    img_begin(&im, 0);
    op0(&im, T_undefined);
    pi32(&im, 1234);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("define_class: integer where the class bytecode belongs", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_object);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("define_class: object where the class bytecode belongs", &im, 0);

    img_begin(&im, 0);
    im.child = 1;
    op0(&im, T_undefined);
    pconst0(&im);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect_runs("define_class: constructor bytecode", &im);

    img_begin(&im, 0);
    im.child = 1;
    op0(&im, T_object);
    pconst0(&im);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect_runs("define_class: refcounted parent without heritage is freed", &im);

    img_begin(&im, 0);
    im.child = 1 + 1;
    op0(&im, T_undefined);
    pconst0(&im);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("define_class: generator bytecode as constructor", &im, 0);

    {
        static const int users[] = { T_return, T_dup, T_typeof, T_throw, T_put_loc0 };
        unsigned i;
        for (i = 0; i < sizeof(users) / sizeof(users[0]); i++) {
            char nm[96];
            img_begin(&im, 0);
            im.child = 1;
            pconst0(&im);
            op0(&im, users[i]);
            if (users[i] == T_dup)
                op0(&im, T_drop);
            if (users[i] != T_return && users[i] != T_throw) {
                if (users[i] != T_put_loc0)
                    op0(&im, T_drop);
                op0(&im, T_return_undef);
            }
            snprintf(nm, sizeof(nm), "function bytecode value used by %s", ops1[users[i]].name);
            expect(nm, &im, 0);
        }
    }
    img_begin(&im, 0);
    im.child = 1;
    pconst0(&im);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect_runs("function bytecode value dropped", &im);
}

static void case_iterator_records(void)
{
    Img im;
    int at;

    img_begin(&im, 0);
    pi32(&im, 5);
    c8(&im, T_set_loc_uninitialized);
    c16(&im, 1);
    c8(&im, T_get_loc);
    c16(&im, 1);
    op0(&im, T_undefined);
    c8(&im, T_for_of_next);
    c8(&im, 0);
    op0(&im, T_return);
    expect("for_of_next: no iterator record (forged array marker)", &im, 0);

    img_begin(&im, 0);
    c8(&im, T_array_from);
    c16(&im, 0);
    op0(&im, T_for_of_start);
    c8(&im, T_for_of_next);
    c8(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_iterator_close);
    op0(&im, T_return_undef);
    expect_runs("for_of_next: after for_of_start", &im);

    img_begin(&im, 0);
    c8(&im, T_array_from);
    c16(&im, 0);
    op0(&im, T_for_of_start);
    op0(&im, T_undefined);
    c8(&im, T_for_of_next);
    c8(&im, 0);
    op0(&im, T_return);
    expect("for_of_next: offset points past the record", &im, 0);

    img_begin(&im, 0);
    c8(&im, T_array_from);
    c16(&im, 0);
    op0(&im, T_for_of_start);
    op0(&im, T_swap);
    op0(&im, T_return);
    expect("catch offset of an iterator record moved", &im, 0);

    img_begin(&im, 0);
    c8(&im, T_array_from);
    c16(&im, 0);
    op0(&im, T_for_of_start);
    op0(&im, T_nip);
    op0(&im, T_return);
    expect("catch offset moved by nip", &im, 0);

    {
        static const int users[] = { T_dup, T_put_loc0, T_typeof, T_return, T_throw, T_for_of_start };
        unsigned i;
        for (i = 0; i < sizeof(users) / sizeof(users[0]); i++) {
            char nm[96];
            img_begin(&im, 0);
            at = jump(&im, T_catch);
            op0(&im, users[i]);
            if (users[i] != T_return && users[i] != T_throw)
                und_done(&im);
            land(&im, at);
            done_kind(&im);
            snprintf(nm, sizeof(nm), "catch offset used by %s", ops1[users[i]].name);
            expect(nm, &im, 0);
        }
    }

    img_begin(&im, 0);
    c8(&im, T_catch);
    c32(&im, (uint32_t)-1);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("catch targeting offset 0 (reads as an iterator record)", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    op0(&im, T_swap);
    op0(&im, T_throw);
    land(&im, at);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect("handler of a moved catch assumes the depth at catch time", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    op0(&im, T_swap);
    op0(&im, T_throw);
    land(&im, at);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    expect_runs("handler of a moved catch at its runtime depth", &im);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    c8(&im, T_for_await_of_next);
    op0(&im, T_return);
    expect("for_await_of_next without a catch slot", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    at = jump(&im, T_for_await_catch_body);
    op0(&im, T_return);
    land(&im, at);
    op0(&im, T_return);
    expect("for_await_catch_body without a catch slot", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_object);
    op0(&im, T_object);
    op0(&im, T_object);
    op0(&im, T_iterator_close);
    op0(&im, T_return_undef);
    expect_runs("iterator_close: refcounted third slot is freed", &im);

    img_begin(&im, 0);
    pi32(&im, 7);
    pi32(&im, 0);
    pi32(&im, 1);
    c8(&im, T_array_from);
    c16(&im, 1);
    op0(&im, T_append);
    op0(&im, T_drop);
    op0(&im, T_return);
    expect_runs("append: target that is not an object", &im);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_nip_catch);
    op0(&im, T_return);
    expect("nip_catch without a catch slot", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    c8(&im, T_for_of_next);
    c8(&im, 0);
    op0(&im, T_return);
    land(&im, at);
    op0(&im, T_return);
    expect("for_of_next on the catch slot of a try", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    op0(&im, T_nip);
    op0(&im, T_return_undef);
    land(&im, at);
    op0(&im, T_return_undef);
    expect("catch offset of a try moved by nip", &im, 0);

    img_begin(&im, 0);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    op0(&im, T_nip1);
    op0(&im, T_return_undef);
    land(&im, at);
    op0(&im, T_return_undef);
    expect("catch offset of a try moved by nip1", &im, 0);

    img_begin(&im, 0);
    at = jump(&im, T_catch);
    op0(&im, T_undefined);
    op0(&im, T_undefined);
    op0(&im, T_iterator_close);
    op0(&im, T_return_undef);
    land(&im, at);
    op0(&im, T_return_undef);
    expect("iterator_close consuming a catch slot as the iterator", &im, 0);

    img_begin(&im, 0);
    at = jump(&im, T_catch);
    {
        int at2 = jump(&im, T_catch);
        op0(&im, T_nip_catch);
        op0(&im, T_return_undef);
        land(&im, at2);
        op0(&im, T_return_undef);
    }
    land(&im, at);
    op0(&im, T_return_undef);
    expect("nip_catch keeping a catch offset as its value", &im, 0);

    {
        int at_h[20], j1, j2, i;
        img_begin(&im, 0);
        im.stack_size = 32;
        j1 = jump(&im, T_gosub);
        for (i = 0; i < 20; i++)
            at_h[i] = jump(&im, T_catch);
        for (i = 0; i < 20; i++)
            op0(&im, T_drop);
        j2 = jump(&im, T_gosub);
        op0(&im, T_return_undef);
        land(&im, j1);
        land(&im, j2);
        op0(&im, T_ret);
        for (i = 0; i < 20; i++) {
            land(&im, at_h[i]);
            op0(&im, T_throw);
        }
        expect_runs("one finally reached again after many other stack types", &im);
    }
}

static void probe_input(Img* im, int kind)
{
    switch (kind) {
    case 0:
        op0(im, T_object);
        break;
    case 1:
        pi32(im, 7);
        break;
    case 2:
        op0(im, T_push_empty_string);
        break;
    case 3:
        c8(im, T_set_loc_uninitialized);
        c16(im, 1);
        c8(im, T_get_loc);
        c16(im, 1);
        break;
    case 4:
        op0(im, T_undefined);
        break;
    case 5:
        c8(im, T_array_from);
        c16(im, 0);
        break;
    case 6:
        c8(im, T_fclosure8);
        c8(im, 0);
        break;
    default:
        pconst0(im);
        break;
    }
}

#define PROBE_KINDS 8

static int probe_skip(int op, int op2)
{
    return op2 < 0 && op == T_regexp;
}

static int probe_modes(const OpInfo* oi)
{
    return oi->fmt == F_u8 || oi->fmt == F_atom_u8 || oi->fmt == F_u16 ? 8 : 1;
}

typedef struct {
    char name[128];
    int accepted;
} ProbeState;

static ProbeState* probe_state;

static void probe_op(int op, int op2)
{
    const OpInfo* oi = op2 >= 0 ? &ops2[op2] : &ops1[op];
    int pops = op2 >= 0 ? oi->n_pop : pops_of(op, oi);
    int pushes = oi->n_push;
    int base, vary, k, i, j;

    if (probe_skip(op, op2))
        return;
    if (op2 < 0 && (op == T_return || op == T_return_undef || op == T_return_async || op == T_ext || op == T_invalid))
        return;
    if (pops == 0)
        return;
    if (op == T_call || op == T_call_method || op == T_call_constructor || op == T_array_from)
        pops = op == T_array_from ? 0 : oi->n_pop;
    for (vary = -1; vary < pops; vary++) {
        for (base = 0; base < 2; base++) {
            for (k = 0; k < PROBE_KINDS * probe_modes(oi); k++) {
                int input = k % PROBE_KINDS, mode = k / PROBE_KINDS;
                Img im;
                char nm[128];
                int at;
                if (vary < 0 && base)
                    continue;
                img_begin(&im, 0);
                im.child = 1;
                for (i = 0; i < pops; i++)
                    probe_input(&im, vary < 0 || i == vary ? input : base);
                at = im.code_len;
                if (op2 >= 0) {
                    c8(&im, T_ext);
                    c8(&im, (uint32_t)op2);
                    for (j = 2; j < oi->size; j++)
                        c8(&im, 0);
                } else {
                    c8(&im, (uint32_t)op);
                    for (j = 1; j < oi->size; j++)
                        c8(&im, 0);
                }
                if (op2 >= 0 ? (oi->fmt == F_atom_loc || oi->fmt == F_atom_i8 || oi->fmt == F_atom_const) : 0)
                    im.code[at + 2] = NATOM_OK;
                else if (oi->fmt == F_atom || oi->fmt == F_atom_u8 || oi->fmt == F_atom_u16)
                    im.code[at + (op2 >= 0 ? 2 : 1)] = NATOM_OK;
                else if (oi->fmt == F_label || oi->fmt == F_label8)
                    im.code[at + 1] = (uint8_t)(oi->size - 1);
                if (probe_modes(oi) > 1)
                    im.code[at + oi->size - (oi->fmt == F_u16 ? 2 : 1)] = (uint8_t)mode;
                for (i = 0; i < pushes && i < 8; i++)
                    op0(&im, T_drop);
                op0(&im, T_return_undef);
                snprintf(nm, sizeof(nm), "probe %s%s vary=%d kind=%d mode=%d base=%d", op2 >= 0 ? "ext." : "", oi->name, vary, input, mode, base);
                memcpy(probe_state->name, nm, sizeof(nm));
                probe_state->accepted += run_hostile(&im);
            }
        }
    }
}

static void probe_forked(int op, int op2)
{
    int st = 0;
    pid_t pid;

    probe_state->name[0] = 0;
    pid = fork();
    if (pid == 0) {
        probe_op(op, op2);
        _exit(0);
    }
    cases++;
    if (pid < 0 || waitpid(pid, &st, 0) < 0 || WIFSIGNALED(st) || WEXITSTATUS(st) != 0) {
        failures++;
        fprintf(stderr, "FAIL %s (signal %d exit %d)\n", probe_state->name,
            WIFSIGNALED(st) ? WTERMSIG(st) : 0, WIFEXITED(st) ? WEXITSTATUS(st) : 0);
    }
}

static void case_value_probe(void)
{
    int op, op2;
    probe_state = mmap(NULL, sizeof(*probe_state), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (probe_state == MAP_FAILED) {
        failures++;
        fprintf(stderr, "FAIL probe: no shared memory\n");
        return;
    }
    for (op = 0; op < T_COUNT_; op++)
        probe_forked(op, -1);
    for (op2 = 0; op2 < T2_COUNT_; op2++)
        probe_forked(T_ext, op2);
    fprintf(stderr, "probe: %d hostile-input images accepted and run\n", probe_state->accepted);
    if (probe_state->accepted < 500) {
        failures++;
        fprintf(stderr, "FAIL probe: too few images accepted\n");
    }
    munmap(probe_state, sizeof(*probe_state));
}

static int roundtrip_source(const char* src, size_t len, const char* name, int flags);

typedef struct {
    char* p;
    size_t len, cap;
    fk_rng_t r;
    int gen, async, loops, label;
} Gen;

static void gs(Gen* g, const char* s)
{
    size_t k = strlen(s);
    if (g->len + k + 1 < g->cap) {
        memcpy(g->p + g->len, s, k);
        g->len += k;
        g->p[g->len] = 0;
    }
}

static void gen_stmt(Gen* g, int depth);

static void gen_block(Gen* g, int depth)
{
    int k = 1 + (int)fk_below(&g->r, depth < 2 ? 3 : 2);
    gs(g, "{ ");
    while (k--)
        gen_stmt(g, depth + 1);
    gs(g, "} ");
}

static void gen_loop(Gen* g, int depth, const char* head)
{
    gs(g, head);
    g->loops++;
    gen_block(g, depth);
    g->loops--;
}

static void gen_stmt(Gen* g, int depth)
{
    uint32_t k = fk_below(&g->r, depth > 4 ? 6 : 24);
    char tmp[64];
    switch (k) {
    case 0:
        gs(g, "x++; ");
        break;
    case 1:
        if (g->loops)
            gs(g, fk_chance(&g->r, 50) ? "if (x) break; " : "if (x) continue; ");
        else
            gs(g, "x = [1, ...[x]]; ");
        break;
    case 2:
        gs(g, g->gen ? (fk_chance(&g->r, 50) ? "x = yield x; " : "x = yield* [x]; ") : "x = `a${x}`; ");
        break;
    case 3:
        gs(g, g->async ? "x = await x; " : "x ||= 2; ");
        break;
    case 4:
        gs(g, fk_chance(&g->r, 50) ? "if (x > 2) return x; " : "if (x < 0) throw x; ");
        break;
    case 5:
        gs(g, g->gen ? "[o.a, o[yield 1] = yield 2, ...o.r] = [x, 2, 3]; " : "[o.a, o.b = 2, ...o.r] = [x]; ");
        break;
    case 6:
        gs(g, "try ");
        gen_block(g, depth);
        gs(g, "catch (e) ");
        gen_block(g, depth);
        break;
    case 7:
        gs(g, "try ");
        gen_block(g, depth);
        gs(g, "finally ");
        gen_block(g, depth);
        break;
    case 8:
        gs(g, "try ");
        gen_block(g, depth);
        gs(g, fk_chance(&g->r, 50) ? "catch { x++; } finally " : "catch ({message}) { x = message; } finally ");
        gen_block(g, depth);
        break;
    case 9:
        gen_loop(g, depth, "for (const v of [1, 2]) ");
        break;
    case 10:
        gen_loop(g, depth, g->gen ? "for (const [a, b = yield a] of [[1]]) " : "for (const [a, {length} = []] of [[1]]) ");
        break;
    case 11:
        gen_loop(g, depth, g->async ? "for await (const v of [1, 2]) " : "for (o.a of [1]) ");
        break;
    case 12:
        gen_loop(g, depth, "for (const k in {a: 1, b: 2}) ");
        break;
    case 13:
        gen_loop(g, depth, "while (x++ < 3) ");
        break;
    case 14:
        gs(g, "switch (x) { case 0: ");
        gen_block(g, depth);
        gs(g, "case 1: break; default: ");
        gen_block(g, depth);
        gs(g, "} ");
        break;
    case 15:
        snprintf(tmp, sizeof(tmp), "L%d: ", g->label++);
        gs(g, tmp);
        gen_block(g, depth);
        break;
    case 16:
        gs(g, g->async ? "{ await using a = null, b = { [Symbol.asyncDispose]() {} }; " : "{ using a = null, b = { [Symbol.dispose]() {} }; ");
        gen_stmt(g, depth + 1);
        gs(g, "} ");
        break;
    case 17:
        gen_loop(g, depth, g->async ? "for (await using u of [null, null]) " : "for (using u of [null, null]) ");
        break;
    case 18:
        gs(g, "o.c = class A { static #p = 1; static { x++; } q = x; m() { return A.#p; } }; ");
        break;
    case 19:
        gs(g, g->gen ? "o.d = class extends (yield Object) { [yield 'k']() {} }; " : "o.d = class extends Object { ['k' + x]() { return super.toString(); } }; ");
        break;
    case 20:
        gs(g, g->async ? "x = await (async () => { for await (const z of [x]) { return z; } })(); " : "x = (() => { for (const z of [x]) { return z; } })(); ");
        break;
    case 21:
        gs(g, "with (o) { x = a; a = x++; } ");
        break;
    case 22:
        gs(g, g->gen ? "try { yield* o.it; } finally { for (const w of [1]) { if (w) return w; } } " : "try { o.f?.(); } finally { for (const w of [1]) { if (w > 1) return w; } } ");
        break;
    default:
        gs(g, g->gen && g->async ? "return yield await x; " : "y = x ? y : o?.a?.[x]; ");
        break;
    }
}

static const char* const gen_heads[] = {
    "function f(x, o) ",
    "function* f(x, o = {}, [y0] = [1]) ",
    "async function f(x, o) ",
    "async function* f(x, {a, ...o} = {}) ",
};

static void case_random_programs(void)
{
    static char src[1 << 16];
    unsigned long i, iters = fk_iters(1200);
    int compiled = 0;

    for (i = 0; i < iters; i++) {
        Gen g;
        int kind = (int)(i % 4), r, strict;
        memset(&g, 0, sizeof(g));
        g.p = src;
        g.cap = sizeof(src);
        {
            char nm[32];
            snprintf(nm, sizeof(nm), "prog%lu", i);
            g.r = fk_stream(nm);
        }
        g.gen = kind == 1 || kind == 3;
        g.async = kind >= 2;
        strict = fk_chance(&g.r, 30);
        if (strict)
            gs(&g, "'use strict'; undeclared = 1; ");
        gs(&g, gen_heads[kind]);
        gs(&g, "{ var y = 0; ");
        {
            int k = 1 + (int)fk_below(&g.r, 4);
            while (k--) {
                size_t mark = g.len;
                gen_stmt(&g, 0);
                if (strict && strstr(src + mark, "with (")) {
                    g.len = mark;
                    src[mark] = 0;
                }
            }
        }
        gs(&g, strict ? "return undeclared = x; } f(1, {})" : "undeclared = x; return y; } f(1, {})");
        r = roundtrip_source(src, g.len, "<random>", JS_EVAL_TYPE_GLOBAL);
        if (r < 0)
            continue;
        compiled++;
        cases++;
        if (r != 1) {
            failures++;
            fprintf(stderr, "FAIL random program %lu falsely rejected (seed %llu):\n%s\n", i, (unsigned long long)fk_seed, src);
        }
    }
    fprintf(stderr, "random programs: %d of %lu compiled and roundtripped\n", compiled, iters);
    if ((unsigned long)compiled < iters / 2) {
        failures++;
        fprintf(stderr, "FAIL random programs: too few compile\n");
    }
}

static void img_many_slots(Img* im, int depth)
{
    int at[48], i;

    img_begin(im, 0);
    im->stack_size = depth + 4;
    for (i = 0; i < depth; i++) {
        int sub, over;
        at[i] = jump(im, T_catch);
        sub = jump(im, T_gosub);
        over = jump(im, T_goto);
        land(im, sub);
        op0(im, T_ret);
        land(im, over);
    }
    op0(im, T_undefined);
    op0(im, T_throw);
    for (i = depth - 1; i >= 0; i--) {
        land(im, at[i]);
        op0(im, T_throw);
    }
}

static void img_nested_catches(Img* im, int depth)
{
    int at[48], i;

    img_begin(im, 0);
    im->stack_size = depth + 4;
    for (i = 0; i < depth; i++)
        at[i] = jump(im, T_catch);
    op0(im, T_undefined);
    op0(im, T_throw);
    for (i = depth - 1; i >= 0; i--) {
        land(im, at[i]);
        op0(im, T_throw);
    }
}

static int load_oom_once(JSRuntime* rt, JSContext* ctx, long k, const char* what)
{
    size_t before = oomrt_refused;
    JSValue v;
    int fired;

    oomrt_fail_at = k;
    v = JS_ReadObject(ctx, buf, n, JS_READ_OBJ_BYTECODE);
    oomrt_fail_at = 0;
    fired = oomrt_refused != before;
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        const char* m = JS_IsNull(e) ? NULL : JS_ToCString(ctx, e);
        cases++;
        if (!fired || (!JS_IsNull(e) && (!m || strcmp(m, "InternalError: out of memory")))) {
            failures++;
            fprintf(stderr, "FAIL %s: load with allocation %ld refused threw %s\n", what, k, m ? m : "null");
        }
        if (m)
            JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, e);
    } else {
        JS_FreeValue(ctx, v);
    }
    JS_RunGC(rt);
    return fired;
}

static void load_oom_sweep(const Img* im, const char* what)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx = JS_NewContext(rt);
    long k, fired = 0;

    emit(im);
    cases++;
    if (!verdict(im)) {
        failures++;
        fprintf(stderr, "FAIL %s: rejected (want accept)\n", what);
    }
    emit(im);
    for (k = 1; k < 200; k++) {
        if (!load_oom_once(rt, ctx, k, what))
            break;
        fired++;
    }
    if (fired < 5) {
        failures++;
        fprintf(stderr, "FAIL %s: only %ld allocations refused\n", what, fired);
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

static void case_load_oom_and_many_slots(void)
{
    Img im;
    int depth;

    for (depth = 1; depth <= 40; depth += (depth < 20 ? 1 : 10)) {
        char nm[64];
        img_many_slots(&im, depth);
        snprintf(nm, sizeof(nm), "%d finally subroutines", depth);
        expect_runs(nm, &im);
        img_nested_catches(&im, depth);
        snprintf(nm, sizeof(nm), "%d nested catches", depth);
        expect_runs(nm, &im);
    }
    img_nested_catches(&im, 40);
    load_oom_sweep(&im, "40 nested catches");
    img_many_slots(&im, 40);
    load_oom_sweep(&im, "40 subroutines");
}

static void w32(uint8_t* p, uint32_t v)
{
    int k;
    for (k = 0; k < 4; k++)
        p[k] = (uint8_t)(v >> (8 * k));
}

static int w_label(uint8_t* c, int at, int op, int target)
{
    c[at] = (uint8_t)op;
    w32(c + at + 1, (uint32_t)(target - (at + 1)));
    return at + 5;
}

static void case_wide_state_ids(void)
{
    enum { PAIRS = 65535 };
    static uint8_t code[16 + PAIRS * 7 + 32];
    int variant;

    for (variant = 0; variant < 2; variant++) {
        int pairs = PAIRS, i, at = 0, a_at, b_at, join, ha, hb, nops, end;
        Img im;
        int path_a = 6, path_b = path_a + 10;

        b_at = path_b + pairs * 6;
        join = b_at + 10;
        ha = join + 2;
        hb = ha + 1;
        nops = hb + 1;
        end = nops + pairs;
        code[at++] = T_undefined;
        at = w_label(code, at, T_if_true, path_b);
        a_at = at;
        at = w_label(code, at, T_catch, ha);
        at = w_label(code, at, T_goto, join);
        for (i = 0; i < pairs; i++) {
            at = w_label(code, at, T_catch, nops + i);
            code[at++] = T_drop;
        }
        at = w_label(code, at, T_catch, variant ? ha : hb);
        at = w_label(code, at, T_goto, join);
        code[at++] = T_drop;
        code[at++] = T_return_undef;
        code[at++] = T_throw;
        code[at++] = T_throw;
        for (i = 0; i < pairs; i++)
            code[at++] = T_nop;
        code[at++] = T_return_undef;
        if (a_at != path_a || at != end + 1) {
            failures++;
            fprintf(stderr, "FAIL wide state ids: layout %d %d\n", at, end);
            return;
        }
        img_begin(&im, 0);
        im.stack_size = 4;
        im.big = code;
        im.big_len = at;
        if (variant)
            expect_runs("65537 stack types, two paths with the same one", &im);
        else
            expect("65537 stack types, ids that agree in their low 16 bits", &im, 0);
    }
}

static void case_many_try_blocks(void)
{
    static const char unit[] = "try { x++; } catch (e) { x--; } ";
    enum { UNITS = 40000 };
    size_t cap = (size_t)UNITS * (sizeof(unit) - 1) + 64, len;
    char* src = malloc(cap);
    JSRuntime* rt;
    JSContext* ctx;
    JSValue obj, v;
    uint8_t* bc;
    size_t bc_len;
    int i, got = -1;

    if (!src)
        return;
    len = (size_t)snprintf(src, cap, "(function(){ var x = 0; ");
    for (i = 0; i < UNITS; i++) {
        memcpy(src + len, unit, sizeof(unit) - 1);
        len += sizeof(unit) - 1;
    }
    len = dyn_snp_adv(len, cap, snprintf(src + len, cap - len, "return x; })()"));
    rt = JS_NewRuntime();
    ctx = JS_NewContext(rt);
    cases++;
    obj = JS_Eval(ctx, src, len, "<many-try>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    bc = JS_IsException(obj) ? NULL : JS_WriteObject(ctx, &bc_len, obj, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    if (bc) {
        obj = JS_ReadObject(ctx, bc, bc_len, JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(obj)) {
            v = JS_EvalFunction(ctx, obj);
            if (JS_ToInt32(ctx, &got, v) < 0)
                got = -1;
            JS_FreeValue(ctx, v);
        }
        js_free(ctx, bc);
    }
    if (got != UNITS) {
        failures++;
        fprintf(stderr, "FAIL %d try blocks (over 65535 stack types): got %d\n", UNITS, got);
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    free(src);
}

static void case_closure_var_name(void)
{
    static const int forms[] = { T2_call_method1_const, T2_call_method1_imm8 };
    unsigned f;
    Img im;
    for (f = 0; f < 2; f++) {
        int k;
        img_begin(&im, 0);
        im.child = 1;
        op0(&im, T_object);
        c8(&im, T_ext);
        c8(&im, (uint32_t)forms[f]);
        c32(&im, NATOM_OK);
        if (forms[f] == T2_call_method1_const) {
            c32(&im, 0);
        } else {
            c8(&im, 1);
            c8(&im, 0);
        }
        for (k = 0; k < 1; k++)
            op0(&im, T_drop);
        op0(&im, T_return_undef);
        expect(f ? "call_method1_imm8 passes cpool bytecode to JS" : "call_method1_const passes cpool bytecode to JS", &im, 0);
    }
    img_begin(&im, 0);
    im.unnamed_vars = 1;
    op0(&im, T_object);
    c8(&im, T_put_var_ref);
    c16(&im, 0);
    op0(&im, T_return_undef);
    expect("global closure variable without a name", &im, 0);
}

static void case_repro(void)
{
    static const int flag_sets[] = {
        JS_READ_OBJ_BYTECODE,
        JS_READ_OBJ_BYTECODE | JS_READ_OBJ_REFERENCE,
        JS_READ_OBJ_BYTECODE | JS_READ_OBJ_ROM_DATA,
    };
    unsigned i;
    for (i = 0; i < sizeof(flag_sets) / sizeof(flag_sets[0]); i++) {
        JSRuntime* rt = JS_NewRuntime();
        JSContext* ctx = JS_NewContext(rt);
        JSValue obj = JS_ReadObject(ctx, repro_make_var_ref_ref, sizeof(repro_make_var_ref_ref), flag_sets[i]);
        cases++;
        if (!JS_IsException(obj)) {
            JSValue v;
            failures++;
            accepted_hostile++;
            fprintf(stderr, "FAIL fuzz_bceval repro accepted under flag set %u\n", i);
            if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE && JS_ResolveModule(ctx, obj) < 0)
                JS_FreeValue(ctx, JS_GetException(ctx));
            v = JS_EvalFunction(ctx, obj);
            if (JS_IsException(v))
                JS_FreeValue(ctx, JS_GetException(ctx));
            else
                JS_FreeValue(ctx, v);
        } else {
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }
}

static const char* const control_sources[] = {
    "var a=1; function f(x,y){ var z=x+y; return function(){ return z+a; }; } f(1,2)();",
    "function* g(){ yield 1; yield* [2,3]; return 4; } for (const v of g()) {}",
    "async function h(){ await 1; for await (const v of [1,2]) {} return 3; } h();",
    "async function* ag(){ yield 1; yield* [2]; await 3; } (async()=>{ for await (const v of ag()) {} })();",
    "class A { #p=1; static s=2; get q(){return this.#p;} m(){ return super.toString(); } } class B extends A { constructor(){ super(); } } new B().q;",
    "label: for (var i=0;i<3;i++){ switch(i){ case 0: continue label; case 1: break; default: break label; } }",
    "try { throw 1 } catch(e) { } finally { var q = 2 } var o={a:1,...{b:2}}; var {a,...r}=o; [1,2].map(x=>x*2);",
    "var t = eval('var u=1; u+1'); (function(){ with({k:1}){ k; } }).call(this);",
    "function outer(){ let a=1,b=2; { let c=3; var fns=[()=>a+c,()=>b]; } for (let i=0;i<2;i++) fns.push(()=>i); return fns; } outer();",
    "function args(){ return arguments.length + (function(...r){return r.length;})(...arguments); } args(1,2,3); `x${1}y${2}`;",
    "var s = 'q'; switch (s) { case 'a': break; case 'q': s = 'r'; break; default: } typeof s === 'string' ? 1 : 2;",
    "label2: { for (var k in {a:1,b:2}) { if (k) break label2; } } 1; ",
    "export default 1;",
    "import.meta; export const e = 1; await 0;",
    "function* g(){ for(;;) { yield 1; } } g().next();",
    "function* g(){ yield 1; throw 1; } try{ for (const v of g()) {} }catch(e){}",
    "async function f(){ await 0; for(;;){ return 1 } } f();",
    "async function* ag(){ switch (1) { case 1: for(;;) yield 1; default: throw 2 } } ag();",
    "async function f(){ await using a = null, b = { async [Symbol.asyncDispose](){} }; for (await using c of [null]) {} } f();",
    "function f(){ using a = null; for (using b of [null]) {} { using c = null; } } f();",
    "((...[a])=>a).length; (function(x,...{length}){}).length;",
    "function t(x){ 'use strict'; return x ? t(x-1) : t.name } t(3);",
};

static int roundtrip_source(const char* src, size_t len, const char* name, int flags)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue obj;
    int ok = 0;
    uint8_t* bc;
    size_t bc_len;

    obj = JS_Eval(ctx, src, len, name, flags | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        ok = -1;
        goto out;
    }
    bc = JS_WriteObject(ctx, &bc_len, obj, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    if (!bc) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        ok = -1;
        goto out;
    }
    obj = JS_ReadObject(ctx, bc, bc_len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj)) {
        JSValue e = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, e);
        if (!m)
            JS_FreeValue(ctx, JS_GetException(ctx));
        fprintf(stderr, "FALSE REJECT %s: %s\n", name, m ? m : "?");
        if (m)
            JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, e);
    } else {
        ok = 1;
        JS_FreeValue(ctx, obj);
    }
    js_free(ctx, bc);
out:
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

static int corpus_file(const char* path)
{
    FILE* f = fopen(path, "rb");
    char* src;
    long len;
    int r;
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    src = malloc((size_t)len + 1);
    if (!src || fread(src, 1, (size_t)len, f) != (size_t)len) {
        fclose(f);
        free(src);
        return -1;
    }
    fclose(f);
    src[len] = 0;
    r = roundtrip_source(src, (size_t)len, path, JS_EVAL_TYPE_GLOBAL);
    if (r < 0)
        r = roundtrip_source(src, (size_t)len, path, JS_EVAL_TYPE_MODULE);
    free(src);
    return r;
}

static int write_seed(const char* dir, const char* file, const uint8_t* p, size_t len)
{
    char path[1024];
    FILE* fp;
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    fp = fopen(path, "wb");
    if (!fp || fwrite(p, 1, len, fp) != len || fclose(fp) != 0) {
        fprintf(stderr, "bc_operands-seeds: cannot write %s\n", path);
        return 1;
    }
    fprintf(stderr, "bc_operands-seeds: %s (%zu bytes)\n", path, len);
    return 0;
}

static int write_image(const char* dir, const char* file, const Img* im, int want)
{
    if (verdict(im) != want) {
        fprintf(stderr, "bc_operands-seeds: FAIL: %s %s\n", file, want ? "does not read back" : "is accepted");
        return 1;
    }
    emit(im);
    return write_seed(dir, file, buf, n);
}

static int emit_stack_seeds(const char* dir)
{
    Img im;
    int at, bad = 0;

    img_begin(&im, 1);
    und_done(&im);
    bad |= write_image(dir, "hostile_18_generator_no_initial_yield.bin", &im, 0);
    img_begin(&im, 3);
    op0(&im, T_initial_yield);
    op0(&im, T_initial_yield);
    und_done(&im);
    bad |= write_image(dir, "hostile_19_two_initial_yield.bin", &im, 0);
    img_begin(&im, 0);
    pi32(&im, 7);
    op0(&im, T_ret);
    c8(&im, T_push_i32);
    c8(&im, T_get_loc);
    c16(&im, 0xffff);
    c8(&im, T_return_undef);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    bad |= write_image(dir, "hostile_20_ret_integer.bin", &im, 0);
    img_begin(&im, 0);
    op0(&im, T_undefined);
    pi32(&im, 1234);
    defclass(&im, 0);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    bad |= write_image(dir, "hostile_21_define_class_integer.bin", &im, 0);
    img_begin(&im, 0);
    pi32(&im, 5);
    c8(&im, T_set_loc_uninitialized);
    c16(&im, 1);
    c8(&im, T_get_loc);
    c16(&im, 1);
    op0(&im, T_undefined);
    c8(&im, T_for_of_next);
    c8(&im, 0);
    op0(&im, T_return);
    bad |= write_image(dir, "hostile_22_for_of_next_forged.bin", &im, 0);
    img_begin(&im, 0);
    op0(&im, T_undefined);
    at = jump(&im, T_catch);
    op0(&im, T_swap);
    op0(&im, T_throw);
    land(&im, at);
    op0(&im, T_drop);
    op0(&im, T_drop);
    op0(&im, T_return_undef);
    bad |= write_image(dir, "hostile_23_moved_catch_depth.bin", &im, 0);
    img_nested_catches(&im, 20);
    bad |= write_image(dir, "valid_nested_catches.bin", &im, 1);
    img_many_slots(&im, 20);
    bad |= write_image(dir, "valid_finally_subroutines.bin", &im, 1);
    img_begin(&im, 3);
    op0(&im, T_initial_yield);
    pi32(&im, 1);
    op0(&im, T_await);
    op0(&im, T_yield);
    op0(&im, T_nip);
    op0(&im, T_return_async);
    bad |= write_image(dir, "valid_async_generator.bin", &im, 1);
    return bad;
}

static int emit_seeds(const char* dir)
{
    Img im;
    int bad = 0;
    Patch loc_ref_uncaptured[] = { { 1, 4, NATOM_OK }, { 5, 2, 1 } };
    Patch var_ref_ref_ok[] = { { 1, 4, NATOM_OK }, { 5, 2, 0 } };

    bad |= write_seed(dir, "hostile_8_make_var_ref_ref_oob.bin", repro_make_var_ref_ref, sizeof(repro_make_var_ref_ref));
    build(&im, T_make_loc_ref, -1, 0, 2, 7, loc_ref_uncaptured, 2, 0);
    emit(&im);
    bad |= write_seed(dir, "hostile_9_make_loc_ref_uncaptured.bin", buf, n);
    build(&im, T_get_loc3, -1, 0, 1, 1, NULL, 0, 0);
    emit(&im);
    bad |= write_seed(dir, "hostile_10_get_loc3_no_such_local.bin", buf, n);
    build(&im, T_await, -1, 1, 1, 1, NULL, 0, 0);
    emit(&im);
    bad |= write_seed(dir, "hostile_11_await_in_plain_function.bin", buf, n);
    img_begin(&im, 0);
    c8(&im, T_undefined);
    c8(&im, T_eval);
    c16(&im, 0);
    c16(&im, 2);
    c8(&im, T_drop);
    c8(&im, T_return_undef);
    im.scope_next_var0 = 2;
    im.scope_next_var1 = 1;
    emit(&im);
    bad |= write_seed(dir, "hostile_12_eval_scope_cycle.bin", buf, n);
    build(&im, T_make_var_ref_ref, -1, 0, 2, 7, var_ref_ref_ok, 2, 0);
    emit(&im);
    if (!verdict(&im)) {
        fprintf(stderr, "bc_operands-seeds: FAIL: valid make_var_ref_ref image does not read back\n");
        bad = 1;
    }
    bad |= write_seed(dir, "valid_make_var_ref_ref.bin", buf, n);

    img_begin(&im, 1);
    c8(&im, T_undefined);
    c8(&im, T_return);
    end_insn(&im, 1);
    emit(&im);
    bad |= write_seed(dir, "hostile_13_return_in_generator.bin", buf, n);
    img_begin(&im, 0);
    c8(&im, T_return_undef);
    c8(&im, T_nop);
    emit(&im);
    bad |= write_seed(dir, "hostile_14_no_terminator.bin", buf, n);
    img_modes(&im, modes_step_after_all, 4);
    emit(&im);
    bad |= write_seed(dir, "hostile_15_using_step_after_all.bin", buf, n);
    img_user_stack(&im);
    c8(&im, T_dup);
    c8(&im, T_null);
    using_op(&im, T2_using_add, 2);
    c8(&im, T_return);
    emit(&im);
    bad |= write_seed(dir, "hostile_16_using_add_user_stack.bin", buf, n);
    img_async_return_with_var_ref(&im);
    emit(&im);
    bad |= write_seed(dir, "hostile_17_async_return_undef_var_ref.bin", buf, n);
    img_modes(&im, modes_compiler_order, 6);
    emit(&im);
    if (!verdict(&im)) {
        fprintf(stderr, "bc_operands-seeds: FAIL: valid using-modes image does not read back\n");
        bad = 1;
    }
    bad |= write_seed(dir, "valid_using_modes.bin", buf, n);
    return bad | emit_stack_seeds(dir);
}

int main(int argc, char** argv)
{
    unsigned i;
    int op, op2;

    if (argc > 2 && strcmp(argv[1], "--emit-seeds") == 0)
        return emit_seeds(argv[2]);
    if (argc > 2 && strcmp(argv[1], "--corpus") == 0) {
        int ok = 0, skipped = 0, bad = 0;
        for (i = 2; i < (unsigned)argc; i++) {
            int r = corpus_file(argv[i]);
            if (r > 0)
                ok++;
            else if (r < 0)
                skipped++;
            else
                bad++;
        }
        fprintf(stderr, "corpus: %d roundtripped, %d uncompilable (skipped), %d falsely rejected\n", ok, skipped, bad);
        return bad ? 1 : 0;
    }

    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    fk_init("test_bc_operands");
    for (i = 0; i < sizeof(control_sources) / sizeof(control_sources[0]); i++) {
        const char* s = control_sources[i];
        int r = roundtrip_source(s, strlen(s), "<control>", JS_EVAL_TYPE_GLOBAL);
        if (r < 0)
            r = roundtrip_source(s, strlen(s), "<control>", JS_EVAL_TYPE_MODULE);
        cases++;
        if (r != 1) {
            failures++;
            fprintf(stderr, "FAIL valid control %u did not roundtrip (%d)\n", i, r);
        }
    }
    for (op = 0; op < T_COUNT_; op++)
        case_op(op, -1);
    for (op2 = 0; op2 < T2_COUNT_; op2++)
        case_op(T_ext, op2);
    case_kinds();
    case_terminator();
    case_async_return();
    case_using_modes();
    case_using_isolation();
    case_scope_next();
    case_generator_state();
    case_ret_values();
    case_define_class();
    case_iterator_records();
    case_value_probe();
    case_load_oom_and_many_slots();
    case_closure_var_name();
    case_wide_state_ids();
    case_many_try_blocks();
    case_random_programs();
    case_repro();
    fprintf(stderr, "test_bc_operands: %d cases, %d failures, %d hostile images accepted\n", cases, failures, accepted_hostile);
    return fk_done("test_bc_operands") || failures ? 1 : 0;
}
