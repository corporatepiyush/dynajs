// tools/js/check-ds-binding-purity.js: the dyna:structures bindings for the core-backed structures stay thin.
// 1. src/core/ds compiles alone: every ds .c with only -Isrc/core/ds, C17, -Wall -Wextra -Werror, linked with an empty main.
// 2. a loop in a binding may only copy or convert (JS values, typed arrays, argument lists); a loop body that calls a
//    dyn_<structure>_* operation or walks core internals (->next, ->prev, ->head, ->tail, ->items, ->buf, ->buckets)
//    belongs in src/core/ds (error-path _new/_init/_free calls excepted), unless the function is on ALLOW below with the measured reason the owner accepted.
// Self-test first: a planted kernel loop and a planted internal walk must be caught, a copy-out loop must pass.
//
//     ./dynajs tools/js/check-ds-binding-purity.js [ROOT]   exit 0 clean, 1 violations, 2 self-test failure
import * as sys from "dyna:sys";
import * as file from "dyna:file";

const BINDINGS = ["deque", "ring-buffer", "list", "heap", "min-max-heap", "indexed-heap", "xarray", "lru", "batch",
    "union-find", "fenwick", "segment-tree", "bitset", "roaring-bitmap"]
    .map((n) => "src/modules/structures/structures-" + n + ".c").concat(["src/modules/structures/structures-internal.h"]);
const CORE_CALL = /\bdyn_(?:deque|circbuf|list|heap|mmheap|iheap|xarray|lru|uf|fenwick|segtree|bitset|roar)_\w+(?=\s*\()/g;
const WALK = /->(?:next|prev|head|tail|hnext|items|buf|buckets|parent|rank|tree|words|c)\b|\.(?:items|buf)\s*\[|->h\s*\[/g;
const LIFECYCLE = /_(?:new|init|free)$/;
const ALLOW = {};

async function drain(pipe) {
    const parts = [], buf = new Uint8Array(65536);
    for (;;) { const n = await pipe.read(buf); if (n <= 0) break; parts.push(buf.slice(0, n)); }
    const all = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    parts.reduce((o, p) => (all.set(p, o), o + p.length), 0);
    return new TextDecoder().decode(all);
}

async function sh(argv) {
    const p = new sys.Spawn(argv[0], argv.slice(1), { stdin: "ignore" });
    const [out, err] = await Promise.all([drain(p.stdout), drain(p.stderr)]);
    const r = await p.wait();
    p.close();
    return { code: r.code ?? -1, all: out + err };
}

function matchClose(t, i, open, close) {
    let d = 0;
    for (; i < t.length; i++) {
        if (t[i] === open) d++;
        else if (t[i] === close && --d === 0) return i;
    }
    return t.length - 1;
}

function stripLiterals(t) {
    return t.replace(/"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'/g, (s) => '"' + " ".repeat(Math.max(0, s.length - 2)) + '"');
}

function loopBodies(body) {
    const out = [], re = /\b(for|while)\s*\(|\bdo\s*\{/g;
    let m;
    while ((m = re.exec(body))) {
        let i;
        if (m[1]) {
            const ps = body.indexOf("(", m.index), pe = matchClose(body, ps, "(", ")");
            i = pe + 1;
            while (i < body.length && /\s/.test(body[i])) i++;
            const cond = body.slice(ps, pe + 1);
            if (body[i] === "{") out.push(cond + body.slice(i, matchClose(body, i, "{", "}") + 1));
            else if (body[i] !== ";") out.push(cond + body.slice(i, body.indexOf(";", i) + 1));
        } else {
            i = body.indexOf("{", m.index);
            out.push(body.slice(i, matchClose(body, i, "{", "}") + 1));
        }
    }
    return out;
}

export function scan(text) {
    const t = stripLiterals(text), res = [];
    const head = /^(?:static\s+)?(?:inline\s+)?[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;{]*?\)\s*\n\{/gm;
    let m;
    while ((m = head.exec(t))) {
        const at = m.index + m[0].length - 1, end = matchClose(t, at, "{", "}");
        const loops = loopBodies(t.slice(at, end + 1));
        if (!loops.length) continue;
        const calls = new Set(), walks = new Set();
        for (const l of loops) {
            for (const c of l.match(CORE_CALL) || []) if (!LIFECYCLE.test(c)) calls.add(c);
            for (const w of l.match(WALK) || []) walks.add(w.replace(/\s+/g, ""));
        }
        res.push({ name: m[1], line: t.slice(0, m.index).split("\n").length, calls: [...calls], walks: [...walks] });
    }
    return res;
}

export function selftest() {
    const planted =
        "static JSValue kernel(JSContext* ctx, int n)\n{\n    for (i = 0; i < n; i++) {\n        dyn_deque_push_back(&d, &c[i]);\n    }\n}\n" +
        "static int walker(dyn_list_t* l)\n{\n    dyn_list_node_t* n;\n    for (n = l->head; n; n = n->next)\n        k++;\n    return k;\n}\n" +
        "static double summer(dyn_fenwick_t* f)\n{\n    for (i = 0; i < f->n; i++)\n        s += dyn_fenwick_prefix(f, i) + f->tree[i];\n    return s;\n}\n" +
        "static JSValue copyout(JSContext* ctx, uint32_t n)\n{\n    uint32_t k = dyn_deque_copy(&d, 0, n, 0, c, NULL, NULL);\n" +
        "    for (i = 0; i < k; i++)\n        JS_SetPropertyUint32(ctx, a, i, v[i]);\n    while (x) { const char* s = \"dyn_list_pop_back(->next)\"; x--; }\n}\n";
    const r = scan(planted);
    const by = Object.fromEntries(r.map((x) => [x.name, x]));
    return r.length === 4 && by.summer.calls.join() === "dyn_fenwick_prefix" && by.summer.walks.includes("->tree") && by.kernel.calls.join() === "dyn_deque_push_back" && by.walker.walks.includes("->head") &&
        by.walker.walks.includes("->next") && by.copyout.calls.length === 0 && by.copyout.walks.length === 0;
}

async function main() {
    const root = scriptArgs.length > 1 ? scriptArgs[1] : ".";
    if (!selftest()) {
        print("FAIL: ds-binding-purity self-test: a planted kernel/walk/summing loop was missed or a copy-out loop was flagged");
        return 2;
    }
    let bad = 0, copyLoops = 0, allowed = 0;
    const dir = root + "/.obj/ds-binding-purity";
    file.makeDir(dir, { recursive: true });
    const empty = dir + "/empty.c";
    file.writeFile(empty, "int main(void) { return 0; }\n");
    const ds = file.readDir(root + "/src/core/ds").map((e) => e.name)
        .filter((n) => n.endsWith(".c")).sort().map((n) => root + "/src/core/ds/" + n);
    const cc = await sh([sys.getEnv("CC") || "cc", "-std=c17", "-Wall", "-Wextra", "-Werror", "-I" + root + "/src/core/ds", ...ds, empty, "-o", dir + "/iso"]);
    if (cc.code !== 0) {
        bad++;
        print("FAIL: src/core/ds does not build alone (cc -std=c17 -Wall -Wextra -Werror -Isrc/core/ds src/core/ds/*.c):\n" + cc.all.split("\n").slice(0, 20).join("\n"));
    }
    for (const rel of BINDINGS) {
        const path = root + "/" + rel;
        if (!file.exists(path)) { bad++; print("FAIL: missing " + rel); continue; }
        for (const f of scan(file.readFile(path))) {
            if (!f.calls.length && !f.walks.length) { copyLoops++; continue; }
            if (ALLOW[f.name]) { allowed++; print(`allow ${rel}:${f.line} ${f.name}: ${ALLOW[f.name]}`); continue; }
            bad++;
            print(`FAIL ${rel}:${f.line} ${f.name}: a binding loop ${f.calls.length ? "calls " + f.calls.join(", ") : ""}` +
                `${f.walks.length ? (f.calls.length ? " and " : "") + "walks " + f.walks.join(", ") : ""}; move the kernel into src/core/ds`);
        }
    }
    print(`ds-binding-purity: core builds alone (${ds.length} files); ${BINDINGS.length} bindings, ${copyLoops} copy/convert loops, ` +
        `${allowed} allowed, ${bad} violation(s); self-test planted 3, caught 3`);
    return bad ? 1 : 0;
}

sys.exit(await main());
