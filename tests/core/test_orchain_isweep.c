// covers: c:src/builtins/builtin-array.c c:src/builtins/builtin-json.c c:src/builtins/builtin-promise.c c:src/modules/config/config-module.c c:src/modules/config/config-toml.c c:src/modules/dataframe/dataframe-approx.c c:src/modules/dataframe/dataframe-inspect.c c:src/modules/dataframe/dataframe-module.c c:src/modules/dataframe/dataframe-records.c c:src/modules/decimal/decimal-arith.c
// covers: c:src/modules/graph/graph-module.c c:src/modules/graph/graph-shortest-path.c c:src/modules/matcher/matcher-aho-corasick.c c:src/modules/mathx/mathx-module.c c:src/modules/mathx/mathx-nd.c c:src/modules/ml/ml-grid-search.c c:src/modules/ml/ml-module.c c:src/modules/ml/ml-persist.c c:src/modules/nn/nn-safetensors.c c:src/modules/protobuf/protobuf-decode.c
// covers: c:src/modules/random/random-sample.c c:src/modules/schema/schema-check.c c:src/modules/schema/schema-validate.c c:src/modules/scrape/scrape-sitemap.c c:src/modules/semver/semver-compare.c c:src/modules/structures/structures-internal.h c:src/modules/structures/structures-kdtree.c c:src/modules/xml/xml-collapse.c c:src/modules/xml/xml-element.c c:src/modules/xml/xml-module.c
// A value consumed by a later step must be freed when an earlier step fails, and not freed again once a setter took it.
// oom:       tests/lib/dyn-oomrt.h refuses allocation N once, for every N; a run must end without a crash (a leaked object
//            aborts in JS_FreeRuntime, a second free is an ASan report under --san) and with no live block after teardown.
// interrupt: tests/lib/dyn-isweep.h fires the one-shot interrupt at every poll of Array.prototype.transpose.
// Usage: test_orchain_isweep (ISWEEP_ONLY=<substring>, OOM_N=<n>, OOM_VERBOSE=1, OOM_STOP=1); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

// __oom_arm() starts the faults after the imports; the *: import cases below sweep the module init itself
#define IMPORT(names, mod) "const { " names " } = await import('" mod "');\n__oom_arm();\n"

static const char* cases[][2] = {
    { "engine: Promise.withResolvers", "const w = Promise.withResolvers(); if (typeof w.resolve === 'function') ok();\n" },
    { "engine: JSON.parse with a reviver", "const r = JSON.parse('{\"a\":[1,2],\"b\":\"text\"}', (k, v) => v); if (r.a[1] === 2) ok();\n" },
    { "engine: into with a step transformer", "const r = [1, 2].into([], (s) => s); if (r.length === 2) ok();\n" },
    { "engine: transduce with a step function", "const r = [1, 2].transduce((s) => s, (a, x) => a + x, 0); if (r === 3) ok();\n" },
    { "engine: iterator groupBy", "const r = [1, 2, 3].values().groupBy((x) => x % 2 ? 'odd' : 'even'); if (r.odd.length === 2) ok();\n" },
    { "graph: mst", IMPORT("Graph", "dyna:graph") "const g = new Graph({ directed: false, weighted: true }); g.addEdge(0, 1, 1.5).addEdge(1, 2, 2.5); if (g.mst().edges.length === 2) ok();\n" },
    { "graph: floydWarshall", IMPORT("Graph", "dyna:graph") "const g = new Graph({ directed: true, weighted: true }); g.addEdge(0, 1, 1.5).addEdge(1, 2, 2.5); if (g.floydWarshall()[0][2] === 4) ok();\n" },
    { "graph: aStar", IMPORT("Graph", "dyna:graph") "const g = new Graph({ directed: true, weighted: true }); g.addEdge(0, 1, 1.5).addEdge(1, 2, 2.5); if (g.aStar(0, 2, () => 0).path.length === 3) ok();\n" },
    { "dataframe: HISTOGRAM", IMPORT("DataFrame", "dyna:dataframe") "const df = new DataFrame({ a: new Float64Array([1, 2, 3, 4]) }); const h = df.HISTOGRAM('a', 2); if (h.counts.length === 2) ok();\n" },
    { "dataframe: SCHEMA", IMPORT("DataFrame", "dyna:dataframe") "const df = new DataFrame({ a: new Float64Array([1, 2]), b: ['x', 'y'] }); if (df.SCHEMA().length === 2) ok();\n" },
    { "dataframe: TO_COLUMNS", IMPORT("DataFrame", "dyna:dataframe") "const df = new DataFrame({ a: new Float64Array([1, 2]), b: ['x', 'y'] }); if (df.TO_COLUMNS().b[1] === 'y') ok();\n" },
    { "decimal: divmod", IMPORT("Decimal", "dyna:decimal") "const r = new Decimal('7').divmod('2'); if (String(r[1]) === '1') ok();\n" },
    { "xml: parse", IMPORT("XMLParse", "dyna:xml") "const x = XMLParse('<a k=\"v\"><b>t</b><b>u</b></a>'); if (x.name === 'a') ok();\n" },
    { "xml: to object", IMPORT("XMLParse, XMLToObject", "dyna:xml") "const o = XMLToObject(XMLParse('<a k=\"v\" j=\"w\"><b>t</b><b>u</b><b>s</b><c><d>x</d></c></a>')); if (o.a) ok();\n" },
    { "xml: import", "const x = await import('dyna:xml'); if (x.SAXParser) ok();\n" },
    { "scrape: import", "const x = await import('dyna:scrape'); if (x.Sitemap) ok();\n" },
    { "scrape: Sitemap.parse", IMPORT("Sitemap", "dyna:scrape") "const u = Sitemap.parse('<urlset><url><loc>http://a.test/1</loc></url><url><loc>http://a.test/2</loc></url></urlset>'); if (u.length === 2) ok();\n" },
    { "semver: sort", IMPORT("sort", "dyna:semver") "const r = sort(['2.0.0', '1.0.0', '1.5.0-rc.1']); if (r[0] === '1.0.0') ok();\n" },
    { "random: sample", IMPORT("Random", "dyna:random") "if (new Random(6).sample([{ a: 1 }, { a: 2 }, { a: 3 }], 2).length === 2) ok();\n" },
    { "random: sample from a sparse array", IMPORT("Random", "dyna:random") "const a = [{ a: 1 }, { a: 2 }, { a: 3 }, { a: 4 }]; delete a[0]; if (new Random(6).sample(a, 4).length === 4) ok();\n" },
    { "protobuf: decode a string map", IMPORT("Proto", "dyna:protobuf") "const S = { fields: [{ name: 'm', number: 1, type: 'message', map: true, keyType: 'string', valueType: 'string' }] }; const r = Proto.decode(Proto.encode({ m: { k: 'value', j: 'other' } }, S), S); if (r.m.k === 'value') ok();\n" },
    { "schema: errors", IMPORT("Schema", "dyna:schema") "const r = Schema.validate({ type: 'object', properties: { a: { type: 'string' } }, required: ['b'] }, { a: 1 }); if (r.errors.length === 2) ok();\n" },
    { "structures: flat entries", IMPORT("XArray", "dyna:structures") "const x = new XArray(); x.set(0, { a: 1 }); x.set(5, { b: 2 }); x.set(9, { c: 3 }); if (x.serialize().length > 0) ok();\n" },
    { "matcher: allIn", IMPORT("MultiMatcher", "dyna:matcher") "if (new MultiMatcher(['he', 'she']).allIn('she').length === 2) ok();\n" },
    { "structures: KDTree knn", IMPORT("KDTree", "dyna:structures") "const t = new KDTree([[0, 0], [1, 1], [2, 2]]); if (t.knn([0, 0], 2).indices.length === 2) ok();\n" },
    { "mathx: import", "const x = await import('dyna:mathx'); if (x.NDArray && x.linalg) ok();\n" },
    { "crypto: import", "const x = await import('dyna:crypto'); if (x) ok();\n" },
    { "config: import", "const x = await import('dyna:config'); if (x.TOML) ok();\n" },
    { "dataframe: import", "const x = await import('dyna:dataframe'); if (x.DataFrame) ok();\n" },
    { "graph: import", "const x = await import('dyna:graph'); if (x.Graph) ok();\n" },
    { "ml: import", "const x = await import('dyna:ml'); if (x.gridSearch) ok();\n" },
    { "ml: gridSearch", "const ml = await import('dyna:ml'); __oom_arm(); const r = await ml.gridSearch((p) => new ml.DecisionTreeClassifier({ maxDepth: p.maxDepth }), [[0], [1], [2], [3]], [0, 0, 1, 1], { maxDepth: [1] }, { k: 2, seed: 1 }); if (r.results.length === 1) ok();\n" },
    { "config: TOML", IMPORT("TOML", "dyna:config") "const r = TOML.parse('a = [1]\\nt = { b = \"x\", c = { d = 1 } }\\n'); if (r.t.c.d === 1) ok();\n" },
    { "nn: safetensors info and metadata", "const N = await import('dyna:nn'); const F = await import('dyna:file'); __oom_arm(); const hdr = JSON.stringify({ __metadata__: { format: 'pt', who: 'me' }, x: { dtype: 'F32', shape: [2], data_offsets: [0, 8] } }); const hb = new TextEncoder().encode(hdr + ' '.repeat((8 - hdr.length % 8) % 8)); const img = new Uint8Array(8 + hb.length + 8); new DataView(img.buffer).setBigUint64(0, BigInt(hb.length), true); img.set(hb, 8); const d = F.makeTempDir('orch_'); const p = String(d) + '/m.safetensors'; F.writeFile(p, img); const st = await N.loadSafetensors(p); if (st.info('x').shape[0] === 2 && st.metadata.who === 'me' && st.names.length === 1) ok(); st.close(); F.removeAll(d);\n" },
};

#define TRANSPOSE "const r = [[1, 2, 3], [4, 5, 6]].transpose(); if (r.length === 3 && r[2][1] === 6) ok();\n"

static int oom_fails, oom_runs;
static long oom_pending;

static JSValue oom_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    oomrt_fail_at = oom_pending;
    return JS_UNDEFINED;
}

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_SetPropertyStr(ctx, g, "__oom_arm", JS_NewCFunction(ctx, oom_arm, "__oom_arm", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oom_pending = n ? n : LONG_MAX;
    oomrt_fail_at = strstr(src, "__oom_arm();") ? 0 : oom_pending;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    // strings are not on the gc list, so a leaked one is only visible as a live block
    if (oomrt_live != 0) {
        if (getenv("OOM_VERBOSE"))
            fprintf(stderr, "oom N=%ld left %ld blocks\n", n, oomrt_live);
        return 4;
    }
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long total = 0, n, stale = 0, crash = 0, ran = 0, failed = 0, firstbad = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    int rc;
    double c0;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d\n", name, getenv("OOM_N"), rc);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_case_done(0, "control run rc=%d", rc);
        return;
    }
    for (n = 1; n <= total; n++) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc == 2 || rc >= 3 || rc < 0) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
            if (getenv("OOM_STOP"))
                break;
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations, %ld failed cleanly\n", name, ran, total, failed);
        isweep_case_done(1, "%ld runs over %ld allocations, %ld failed cleanly", ran, total, failed);
    }
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    int rc;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1200);
    isweep_case("engine: transpose", TRANSPOSE, 20000);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        alarm(1200);
        oom_case(cases[i][0], cases[i][1]);
    }
    isweep_leave_workdir();
    rc = isweep_report("orchain_isweep");
    printf("orchain_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
