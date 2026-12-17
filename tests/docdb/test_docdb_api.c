// covers: c:src/modules/docdb/docdb-collection.c c:src/modules/docdb/docdb-index.c c:src/modules/docdb/docdb-stream.c c:src/core/docdb/dd-db.c -- refused libc allocations on the pin and snapshot-copy paths of dyna:docdb
// The docdb module, its core and the BSON writer are compiled into this target with malloc, calloc and realloc routed here
// (tests/ctest/run.sh), so allocation k of one call can be refused; the JS heap is untouched. For every k until a run has
// nothing left to refuse: the call throws out of memory (a result would mean the failure was ignored: find() would run
// unpinned), and the database still answers afterwards. A change event whose copy was refused is delivered by the next call.
// Usage: test_docdb_api [CASE-SUBSTRING].
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#undef malloc
#undef calloc
#undef realloc
void* malloc(size_t n);
void* calloc(size_t a, size_t b);
void* realloc(void* p, size_t n);

static long fail_at, seen;
static int refused;
static int fails, checks;

static int refuse(void)
{
    if (fail_at && __atomic_add_fetch(&seen, 1, __ATOMIC_SEQ_CST) == fail_at) {
        refused = 1;
        return 1;
    }
    return 0;
}

void* dda_malloc(size_t n)
{
    return refuse() ? NULL : malloc(n);
}

void* dda_calloc(size_t a, size_t b)
{
    return refuse() ? NULL : calloc(a, b);
}

void* dda_realloc(void* p, size_t n)
{
    return refuse() ? NULL : realloc(p, n);
}

static JSValue h_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t k = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt32(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    seen = 0;
    refused = 0;
    fail_at = k;
    return JS_UNDEFINED;
}

static JSValue h_disarm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    fail_at = 0;
    return JS_NewBool(ctx, refused);
}

static JSValue h_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* what;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "check(ok, what)");
    checks++;
    if (JS_ToBool(ctx, argv[0]))
        return JS_UNDEFINED;
    fails++;
    what = JS_ToCString(ctx, argv[1]);
    if (!what)
        return JS_EXCEPTION;
    printf("  FAIL: %s\n", what);
    JS_FreeCString(ctx, what);
    return JS_UNDEFINED;
}

#define PRE                                                                                                          \
    "const D = await import(\"dyna:docdb\");\n"                                                                      \
    "const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);\n"                                              \
    "const make = () => { const db = new D.Database(); const c = db.collection(\"c\"); c.insertMany([{ _id: 1, a: 1 }, { _id: 2, a: 2 }]); return { db, c }; };\n" \
    "const sweep = (name, setup, op, want, after, soft) => { let hit = 0; for (let k = 1; k <= 400; k++) { const s = setup(); arm(k); let r, err; try { r = op(s); } catch (e) { err = e; } const no = disarm();\n" \
    "  if (!no) { check(!err && same(r, want), name + \" clean run k=\" + k + \": \" + (err || JSON.stringify(r))); check(hit > 0, name + \": nothing was refused\"); s.db.close(); return; }\n" \
    "  if (soft && err === undefined) { check(same(r, want), name + \" k=\" + k + \": tolerated, got \" + JSON.stringify(r)); after(s, name + \" k=\" + k); s.db.close(); continue; }\n"                                \
    "  hit++; check(err !== undefined && /out of memory|memory is exhausted/.test(err.message), name + \" k=\" + k + \": a refused allocation gave \" + (err ? err.message : JSON.stringify(r)));\n" \
    "  if (err && after) after(s, name + \" k=\" + k); s.db.close(); }\n"                                              \
    "  check(false, name + \": still refusing after 400 allocations\"); };\n"                                          \
    "const alive = (s, n) => check(s.c.countDocuments() > 0, n + \": the collection answers\");\n"

static const char* const watched =
    "const watch = () => { const s = make(); s.cs = s.c.watch(); return s; };\n"
    "const seen = (e) => e && [e.operationType, e.documentKey, e.updateDescription || null];\n"
    "for (const [name, op, want] of [[\"updateOne\", (s) => s.c.updateOne({ a: 1 }, { $set: { a: 9 }, $unset: { z: 1 } }), [\"update\", { _id: 1 }, { updatedFields: { a: 9 }, removedFields: [] }]],\n"
    "  [\"unset\", (s) => s.c.updateOne({ a: 1 }, { $unset: { a: 1 } }), [\"update\", { _id: 1 }, { updatedFields: {}, removedFields: [\"a\"] }]],\n"
    "  [\"insertOne\", (s) => s.c.insertOne({ _id: 3 }), [\"insert\", { _id: 3 }, null]],\n"
    "  [\"deleteOne\", (s) => s.c.deleteOne({ a: 2 }), [\"delete\", { _id: 2 }, null]]]) {\n"
    "  let hit = 0, clean = false;\n"
    "  for (let k = 1; k <= 400 && !clean; k++) { const s = watch(); const before = JSON.stringify(s.c.find()); arm(k); let err; try { op(s); } catch (e) { err = e; } clean = !disarm();\n"
    "    let ev = null, lost; try { ev = s.cs.tryNext(); } catch (e) { lost = e; }\n"
    "    const wrote = JSON.stringify(s.c.find()) !== before;\n"
    "    if (!clean) hit++;\n"
    "    if (clean) check(!err && wrote && same(seen(ev), want), name + \" clean run: \" + JSON.stringify(seen(ev)));\n"
    "    else if (!wrote) check(err !== undefined && !ev, name + \" k=\" + k + \": nothing written, got \" + (err ? JSON.stringify(seen(ev)) : \"no error\"));\n"
    "    else check(lost ? /resume point/.test(lost.message) : same(seen(ev), want), name + \" k=\" + k + \": written, the event is \" + (lost ? lost.message : JSON.stringify(seen(ev))));\n"
    "    s.db.close(); }\n"
    "  check(clean && hit > 0, name + \": swept to a clean run\"); }\n";

static const char* const cases[][2] = {
    { "find pins the snapshot before decoding",
        "sweep(\"find\", make, (s) => s.c.find(), [{ _id: 1, a: 1 }, { _id: 2, a: 2 }], alive);\n"
        "sweep(\"findOne\", make, (s) => s.c.findOne({ _id: 2 }), { _id: 2, a: 2 }, alive);\n" },
    { "find-and-modify decodes a copy",
        "sweep(\"findOneAndUpdate before\", make, (s) => s.c.findOneAndUpdate({ _id: 1 }, { $set: { a: 9 } }), { _id: 1, a: 1 }, (s, n) => check(same(s.c.findOne({ _id: 1 }), { _id: 1, a: 1 }), n + \": unchanged\"));\n"
        "sweep(\"findOneAndUpdate after\", make, (s) => s.c.findOneAndUpdate({ _id: 1 }, { $set: { a: 9 } }, { returnDocument: \"after\" }), { _id: 1, a: 9 }, alive);\n"
        "sweep(\"findOneAndDelete\", make, (s) => s.c.findOneAndDelete({ _id: 1 }), { _id: 1, a: 1 }, (s, n) => { if (s.c.findOne({ _id: 1 }) === null) s.c.insertOne({ _id: 1, a: 1 }); check(s.c.find({ _id: 1 }).length === 1 && s.c.countDocuments() === 2, n + \": one document per _id\"); }, true);\n" },
    { "listIndexes copies the specs",
        "const idx = () => { const s = make(); s.c.createIndex({ a: 1 }); s.c.createIndex({ a: -1, _id: 1 }); return s; };\n"
        "const w = idx(); const want = w.c.listIndexes(); w.db.close(); check(want.length === 3, \"three indexes\");\n"
        "sweep(\"listIndexes\", idx, (s) => s.c.listIndexes(), want, alive);\n" },
    { "a change event is copied before it is decoded",
        "const watch = () => { const db = new D.Database(); const c = db.collection(\"c\"); const cs = c.watch(); c.insertOne({ _id: 1, a: 1 }); return { db, c, cs }; };\n"
        "const doc = (s) => { const e = s.cs.tryNext(); return e && e.fullDocument; };\n"
        "sweep(\"tryNext\", watch, doc, { _id: 1, a: 1 }, (s, n) => check(same(doc(s), { _id: 1, a: 1 }), n + \": the event is still there\"));\n" },
    { "index scans, id lookups and sorts answer or throw",
        "const idx = () => { const s = make(); s.c.createIndex({ a: 1 }); return s; };\n"
        "const one = [{ _id: 1, a: 1 }], two = [{ _id: 1, a: 1 }, { _id: 2, a: 2 }];\n"
        "sweep(\"eq\", idx, (s) => s.c.find({ a: 1 }), one, alive);\n"
        "sweep(\"in\", idx, (s) => s.c.find({ a: { $in: [1, 2] } }), two, alive);\n"
        "sweep(\"range\", idx, (s) => s.c.find({ a: { $gt: 1 } }), [{ _id: 2, a: 2 }], alive);\n"
        "sweep(\"id in\", make, (s) => s.c.find({ _id: { $in: [1, 2] } }), two, alive);\n"
        "sweep(\"sort\", make, (s) => s.c.find({}, { sort: { a: -1 } }), [two[1], two[0]], alive);\n"
        "sweep(\"count\", idx, (s) => s.c.countDocuments({ a: 2 }), 1, alive);\n"
        "sweep(\"distinct\", make, (s) => s.c.distinct(\"a\"), [1, 2], alive);\n"
        "sweep(\"upsert of an existing _id\", make, (s) => { const r = s.c.updateOne({ _id: 2 }, { $set: { a: 5 } }, { upsert: true }); return [r.matchedCount, s.c.countDocuments()]; }, [1, 2], (s, n) => check(s.c.find({ _id: 2 }).length === 1 && s.c.countDocuments() === 2, n + \": no second document\"));\n" },
    { "updateLookup reads the current document or throws",
        "const watch = () => { const s = make(); s.cs = s.c.watch([], { fullDocument: \"updateLookup\" }); s.c.updateOne({ _id: 2 }, { $set: { a: 9 } }); return s; };\n"
        "sweep(\"updateLookup\", watch, (s) => s.cs.tryNext().fullDocument, { _id: 2, a: 9 });\n" },
    { "a watched write delivers its event or reports it lost", NULL },
};

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    return ctx;
}

static void run_case(const char* name, const char* body)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g;
    char src[4096];
    int rc, before = checks;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 1));
    JS_SetPropertyStr(ctx, g, "disarm", JS_NewCFunction(ctx, h_disarm, "disarm", 0));
    JS_SetPropertyStr(ctx, g, "check", JS_NewCFunction(ctx, h_check, "check", 2));
    JS_FreeValue(ctx, g);
    snprintf(src, sizeof(src), "%s%s", PRE, body);
    v = JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v);
    if (rc)
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (!rc)
        rc = js_std_loop(ctx);
    checks++;
    if (rc || checks - before < 2) {
        fails++;
        printf("  FAIL: [%s] did not run to the end\n", name);
    }
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

int main(int argc, char** argv)
{
    size_t i;
    alarm(300);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        printf("case: %s\n", cases[i][0]);
        fflush(stdout);
        run_case(cases[i][0], cases[i][1] ? cases[i][1] : watched);
    }
    printf("docdb_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
