// covers: dyna:structures.SyntaxTree
// SyntaxTree: build/query results against a JS reference model on random forests,
// save/load/clone round trips, corrupted files, limit edges, hostile getters,
// detached buffers and native memory limits.
import { setNativeMemoryLimit, getEnv } from "dyna:sys";
import * as file from "dyna:file";
import { suite } from "../lib/kit.js";
import { CRC32C } from "dyna:hash";
import { SyntaxTree } from "dyna:structures";

const t = suite("structures_syntax_tree");
const NONE = 0xFFFFFFFF;
const tmp = (name) => new file.Path((getEnv("TMPDIR") || ".") + "/" + name);
let seed = 0x9E3779B9;
function rnd(n) { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; }

function forest(n, nk, withOrder) {
    const parent = new Uint32Array(n), kind = new Uint16Array(n), order = new Uint32Array(n);
    const perm = Array.from({ length: n }, (_, i) => i);
    for (let i = n - 1; i > 0; i--) { const j = rnd(i + 1); [perm[i], perm[j]] = [perm[j], perm[i]]; }
    for (let r = 0; r < n; r++) {
        const v = perm[r];
        parent[v] = r === 0 || rnd(12) === 0 ? NONE : perm[rnd(r)];
        kind[v] = rnd(nk);
        order[v] = rnd(1 << 20) * (rnd(3) ? 1 : 4096);
    }
    return withOrder ? { parent, kind, order } : { parent, kind };
}

function model(c, n) {
    const kids = Array.from({ length: n + 1 }, () => []);
    const idx = Array.from({ length: n }, (_, i) => i).sort((a, b) => (c.order ? c.order[a] - c.order[b] : 0) || a - b);
    for (const v of idx) kids[c.parent[v] === NONE ? n : c.parent[v]].push(v);
    const orig = [], end = new Array(n), depth = new Array(n), stack = [[n, 0]], pre = new Array(n);
    while (stack.length) {
        const top = stack[stack.length - 1];
        if (top[1] < kids[top[0]].length) {
            const ch = kids[top[0]][top[1]++];
            pre[ch] = orig.length; depth[orig.length] = stack.length - 1; orig.push(ch); stack.push([ch, 0]);
        } else { if (top[0] !== n) end[pre[top[0]]] = orig.length; stack.pop(); }
    }
    return { orig, end, depth, roots: kids[n].length };
}

const kinds = ["Root", "Call", "If", "Id", "Lit", "a\0b"];

t.test("fromParents matches the reference model", (a) => {
    for (const n of [0, 1, 2, 3, 17, 300, 4000]) {
        for (const withOrder of [false, true]) {
            const c = forest(n, kinds.length, withOrder);
            const x = SyntaxTree.fromParents(c, { kinds });
            const m = model(c, n);
            a.eq(x.size, n, "size");
            a.eq(x.roots, m.roots, "roots");
            a.deep(Array.from(x.column("orig")), m.orig, "orig n=" + n);
            a.deep(Array.from(x.column("end")), m.end, "end n=" + n);
            a.deep(Array.from(x.column("depth")), m.depth, "depth n=" + n);
            const kc = x.column("kind"), par = x.column("parent");
            let bad = 0;
            for (let i = 0; i < n; i++) {
                if (kc[i] !== c.kind[m.orig[i]]) bad++;
                const p = c.parent[m.orig[i]];
                if (p === NONE ? x.parent(i) !== -1 || par[i] !== NONE : m.orig[par[i]] !== p) bad++;
                if (x.kindName(i) !== kinds[kc[i]]) bad++;
            }
            a.eq(bad, 0, "per-node columns n=" + n);
            for (let k = 0; k < kinds.length; k++) {
                const all = []; for (let i = 0; i < n; i++) if (kc[i] === k) all.push(i);
                a.deep(Array.from(x.ofKind(k)), all, "ofKind");
                a.deep(Array.from(x.ofKind(kinds[k])), all, "ofKind by name");
                for (let q = 0; q < Math.min(n, 20); q++) {
                    const r = rnd(n);
                    a.deep(Array.from(x.ofKind(k, r)), all.filter((i) => i >= r && i < x.end(r)), "ofKind sub");
                    let an = x.parent(r); while (an !== -1 && kc[an] !== k) an = x.parent(an);
                    a.eq(x.ancestorOfKind(r, k), an, "ancestorOfKind");
                    const s = rnd(n);
                    let up = x.parent(s); while (up !== -1 && up !== r) up = x.parent(up);
                    a.eq(x.isAncestor(r, s), up === r, "isAncestor");
                    const ch = []; for (let i = r + 1; i < x.end(r); i = x.end(i)) ch.push(i);
                    a.deep(Array.from(x.children(r)), ch, "children");
                }
            }
            a.eq(x.children().length, m.roots, "children() = roots");
        }
    }
});

t.test("optional columns, names and spans", (a) => {
    const parent = new Uint32Array([NONE, 0, 0]), kind = new Uint16Array([0, 1, 1]);
    const x = SyntaxTree.fromParents({ parent, kind, role: new Uint8Array([0, 1, 0]), tok: new Uint32Array([0, 1, 4]), tokEnd: new Uint32Array([9, 3, 8]), value: new Uint32Array([7, 8, NONE]) }, { kinds: ["A", "B"], roles: ["none", "callee"] });
    a.deep(x.kinds, ["A", "B"]);
    a.deep(x.roles, ["none", "callee"]);
    a.eq(x.role(1), 1);
    a.deep(x.span(2), [4, 8]);
    a.eq(x.value(2), NONE);
    const y = SyntaxTree.fromParents({ parent, kind }, { kinds: ["A", "B"] });
    a.eq(y.role(0), undefined);
    a.eq(y.span(0), undefined);
    a.eq(y.value(0), undefined);
    a.eq(y.column("tok"), undefined);
    a.eq(x.kindName(0), "A");
    a.ok(!x.equals(y) && x.equals(x.clone()) && !x.equals({}), "equals");
    a.ok(x.memoryUsage > 0, "memoryUsage");
    const rn = SyntaxTree.fromParents({ parent, kind }, { kinds: ["A", "B"], roles: ["r"] });
    a.deep(rn.roles, [], "role names dropped without a role column");
    const rp = tmp("st-roles.bin");
    rn.save(rp, { fsync: false });
    a.ok(SyntaxTree.load(rp).equals(rn), "round trip without role column");
    file.remove(rp);
    const sab = new Uint32Array(new SharedArrayBuffer(12)); sab.fill(NONE);
    a.throws(() => SyntaxTree.fromParents({ parent: sab, kind: new Uint16Array(3) }, { kinds }), TypeError, "shared parent");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array(3).fill(NONE), kind: new Uint16Array(new SharedArrayBuffer(6)) }, { kinds }), TypeError, "shared kind");
});

t.test("refusals and limit edges", (a) => {
    const one = new Uint32Array([NONE]), k0 = new Uint16Array(1);
    a.throws(() => new SyntaxTree(), TypeError);
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([1, 0]), kind: new Uint16Array(2) }, { kinds }), RangeError, "cycle");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([0]), kind: k0 }, { kinds }), RangeError, "self parent");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([2, NONE]), kind: new Uint16Array(2) }, { kinds }), RangeError, "parent = n");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: new Uint16Array([6]) }, { kinds }), RangeError, "kind = nkinds");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0, role: new Uint8Array([1]) }, { kinds, roles: ["r"] }), RangeError, "role = nroles");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0, role: new Uint8Array([0]) }, { kinds }), RangeError, "role without names");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0, tok: new Uint32Array([2]), tokEnd: new Uint32Array([1]) }, { kinds }), RangeError, "tok > tokEnd");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0, tok: new Uint32Array([2]) }, { kinds }), RangeError, "tok alone");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array(2), kind: k0 }, { kinds }), RangeError, "length mismatch");
    a.throws(() => SyntaxTree.fromParents({ parent: [NONE], kind: k0 }, { kinds }), TypeError, "plain array");
    a.throws(() => SyntaxTree.fromParents({ parent: new Int32Array([-1]), kind: k0 }, { kinds }), TypeError, "Int32Array");
    a.throws(() => SyntaxTree.fromParents({ parent: one }, { kinds }), TypeError, "kind missing");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0 }), TypeError, "no options");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0 }, { kinds: [] }), RangeError, "zero kinds");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0 }, { kinds: [1] }), TypeError, "non-string kind");
    const k65536 = Array.from({ length: 65536 }, (_, i) => "k" + i);
    const big = SyntaxTree.fromParents({ parent: one, kind: new Uint16Array([65535]) }, { kinds: k65536 });
    a.eq(big.kindName(0), "k65535", "65536 kinds");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0 }, { kinds: k65536.concat(["x"]) }), RangeError, "65537 kinds");
    const r256 = Array.from({ length: 256 }, (_, i) => "r" + i);
    a.eq(SyntaxTree.fromParents({ parent: one, kind: k0, role: new Uint8Array([255]) }, { kinds, roles: r256 }).role(0), 255, "256 roles");
    a.throws(() => SyntaxTree.fromParents({ parent: one, kind: k0 }, { kinds, roles: r256.concat(["x"]) }), RangeError, "257 roles");
    const x = SyntaxTree.fromParents({ parent: one, kind: k0 }, { kinds });
    for (const bad of [-1, 1, 0.5, NaN, 2 ** 32, "zz"]) a.throws(() => x.parent(bad), RangeError, "node " + String(bad));
    a.throws(() => x.ofKind("nope"), RangeError);
    a.throws(() => x.ofKind(6), RangeError);
    a.throws(() => x.column("nope"), RangeError);
    a.throws(() => x.column(1), TypeError);
    const e = SyntaxTree.fromParents({ parent: new Uint32Array(0), kind: new Uint16Array(0) }, { kinds });
    a.eq(e.size, 0);
    a.eq(e.children().length, 0);
    a.eq(e.ofKind(0).length, 0);
});

t.test("deep chain and wide star stay iterative", (a) => {
    const n = 1 << 20, parent = new Uint32Array(n), kind = new Uint16Array(n);
    for (let i = 0; i < n; i++) parent[i] = i - 1;
    parent[0] = NONE;
    const chain = SyntaxTree.fromParents({ parent, kind }, { kinds });
    a.eq(chain.depth(n - 1), n - 1);
    a.eq(chain.end(0), n);
    a.eq(chain.ancestorOfKind(n - 1, 1), -1);
    parent.fill(0); parent[0] = NONE;
    const star = SyntaxTree.fromParents({ parent, kind }, { kinds });
    a.eq(star.children(0).length, n - 1);
    a.eq(star.depth(n - 1), 1);
});

t.test("hostile getters, proxies and detached buffers", (a) => {
    const kind = new Uint16Array(1);
    a.throws(() => SyntaxTree.fromParents({ get parent() { throw new SyntaxError("boom"); }, kind }, { kinds }), SyntaxError, "getter throws");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([NONE]), kind }, { get kinds() { throw new EvalError("k"); } }), EvalError, "kinds getter throws");
    const ab = new ArrayBuffer(4);
    new Uint32Array(ab)[0] = NONE;
    const parent = new Uint32Array(ab);
    a.throws(() => SyntaxTree.fromParents({ parent, kind }, { kinds, get roles() { ab.transfer(); return undefined; } }), TypeError, "detached before use");
    const rab = new ArrayBuffer(8, { maxByteLength: 8 });
    const p2 = new Uint32Array(rab); p2.fill(NONE);
    a.throws(() => SyntaxTree.fromParents({ parent: p2, kind: new Uint16Array(2) }, { kinds, get roles() { rab.resize(4); return undefined; } }), RangeError, "shrunk before use");
    const prox = new Proxy({ parent: new Uint32Array([NONE]), kind }, {});
    a.eq(SyntaxTree.fromParents(prox, new Proxy({ kinds }, {})).size, 1, "proxies");
    let calls = 0;
    const x = SyntaxTree.fromParents({ parent: new Uint32Array([NONE, 0]), kind: new Uint16Array(2) }, { kinds });
    a.eq(x.parent({ valueOf() { calls++; return 1; } }), 0, "valueOf node");
    a.eq(calls, 1);
    a.throws(() => x.parent({ valueOf() { throw new URIError("v"); } }), URIError);
    a.throws(() => SyntaxTree.prototype.parent.call({}, 0), TypeError, "wrong this");
});

t.test("native memory limit fails cleanly", (a) => {
    const c = forest(200000, 4, true);
    setNativeMemoryLimit(64 * 1024);
    let err;
    try { SyntaxTree.fromParents(c, { kinds }); } catch (e) { err = e; } finally { setNativeMemoryLimit(0); }
    a.ok(err instanceof Error, "limited build throws");
    a.eq(SyntaxTree.fromParents(c, { kinds }).size, 200000, "works after lifting");
});

t.test("save/load round trip and corrupted files", (a) => {
    const c = forest(3000, kinds.length, true);
    const x = SyntaxTree.fromParents({ ...c, tok: new Uint32Array(3000), tokEnd: new Uint32Array(3000).fill(5), value: c.order, role: new Uint8Array(3000).fill(1) }, { kinds, roles: ["a", "b"] });
    const p = tmp("st.bin");
    x.save(p, { fsync: false });
    const y = SyntaxTree.load(p);
    a.ok(y.equals(x), "round trip");
    a.deep(Array.from(y.column("parent")), Array.from(x.column("parent")), "parent rebuilt");
    a.deep(Array.from(y.ofKind(2)), Array.from(x.ofKind(2)), "kind index rebuilt");
    const bytes = file.readFile(p, { bytes: true });
    const q = tmp("st-bad.bin");
    let rejected = 0, accepted = 0, wrong = 0;
    for (let it = 0; it < 400; it++) {
        const b = new Uint8Array(bytes);
        const flips = 1 + rnd(4);
        for (let f = 0; f < flips; f++) b[rnd(b.length)] ^= 1 << rnd(8);
        file.writeFile(q, b);
        try {
            const z = SyntaxTree.load(q, { verify: false });
            accepted++;
            for (let i = 0; i < z.size; i++) {
                const pp = z.parent(i);
                if (pp !== -1 && !(z.isAncestor(pp, i) && z.end(i) <= z.end(pp))) { wrong++; break; }
            }
        } catch (e) { if (e instanceof Error) rejected++; else wrong++; }
    }
    a.eq(wrong, 0, "every accepted file is a valid tree");
    a.ok(rejected > 0, "corruption detected (" + rejected + " rejected, " + accepted + " accepted)");
    for (const cut of [0, 10, bytes.length >> 1, bytes.length - 1]) {
        file.writeFile(q, bytes.subarray(0, cut));
        a.throws(() => SyntaxTree.load(q), Error, "truncated at " + cut);
    }
    file.remove(p);
    file.remove(q);
});

function forge(end, orig, kind) {
    const B = [];
    const u8 = (v) => B.push(v & 0xff), u16 = (v) => { u8(v); u8(v >>> 8); }, u32 = (v) => { u16(v); u16(v >>> 16); };
    const n = end.length;
    u32(n); u32(0); u32(1); u32(1); u8(65); u32(0);
    end.forEach(u32); orig.forEach(u32); kind.forEach(u16);
    const P = B.splice(0);
    u8(0x44); u8(0x59); u8(0x4E); u8(0x53); u16(1); u16(52); u32(0); u32(P.length); u32(0);
    P.forEach(u8);
    u32(CRC32C(new Uint8Array(B)) >>> 0);
    return new Uint8Array(B);
}

t.test("forged records with a valid checksum are re-validated", (a) => {
    const good = SyntaxTree.deserialize(forge([3, 3, 3], [0, 1, 2], [0, 0, 0]));
    a.eq(good.size, 3, "chain accepted");
    a.eq(good.parent(2), 1, "parent rebuilt");
    a.eq(good.depth(2), 2, "depth rebuilt");
    const bad = {
        "child past parent": [[2, 3, 3], [0, 1, 2], [0, 0, 0]],
        "end <= i": [[3, 3, 2], [0, 1, 2], [0, 0, 0]],
        "end > n": [[3, 4, 3], [0, 1, 2], [0, 0, 0]],
        "orig duplicate": [[3, 3, 3], [0, 1, 1], [0, 0, 0]],
        "orig >= n": [[3, 3, 3], [0, 1, 3], [0, 0, 0]],
        "kind >= nkinds": [[3, 3, 3], [0, 1, 2], [0, 1, 0]],
    };
    for (const [name, [e, o, k]] of Object.entries(bad)) a.throws(() => SyntaxTree.deserialize(forge(e, o, k)), Error, name);
});

t.test("preorder, topological and general build paths agree", (a) => {
    let seed = 99;
    const rnd = (n) => { seed = (seed * 1103515245 + 12345) >>> 0; return seed % n; };
    const ks = ["A", "B", "C", "D"];
    for (const n of [0, 1, 2, 3, 17, 300, 5000]) {
        for (const shape of ["random", "bfs", "pre", "forest", "chain", "star"]) {
            const parent = new Uint32Array(n), kind = new Uint16Array(n), tok = new Uint32Array(n), tokEnd = new Uint32Array(n), value = new Uint32Array(n), role = new Uint8Array(n);
            for (let i = 0; i < n; i++) {
                parent[i] = i === 0 ? NONE : shape === "random" ? rnd(i) : shape === "bfs" ? (i - 1) >>> 2 : shape === "forest" ? (rnd(4) === 0 ? NONE : rnd(i)) : shape === "chain" ? i - 1 : shape === "star" ? 0 : NONE;
                kind[i] = rnd(4); tok[i] = rnd(100); tokEnd[i] = tok[i] + rnd(5); value[i] = rnd(1e6); role[i] = rnd(2);
            }
            if (shape === "pre") {
                const st = [];
                for (let i = 0; i < n; i++) { const d = st.length ? rnd(st.length + 1) : 0; st.length = d; parent[i] = d ? st[d - 1] : NONE; st.push(i); }
            }
            const cols = { parent, kind, tok, tokEnd, value, role };
            const opt = { kinds: ks, roles: ["", "r"] };
            const fast = SyntaxTree.fromParents(cols, opt);
            const slow = SyntaxTree.fromParents({ ...cols, order: Uint32Array.from({ length: n }, (_, i) => i) }, opt);
            a.ok(fast.equals(slow), shape + " " + n + " equals");
            for (const c of ["parent", "end", "depth", "orig", "kind", "role", "tok", "tokEnd", "value"]) a.deep([...fast.column(c)], [...slow.column(c)], shape + " " + n + " " + c);
            a.eq(fast.roots, slow.roots, shape + " roots");
            for (let k = 0; k < 4; k++) a.deep([...fast.ofKind(k)], [...slow.ofKind(k)], shape + " ofKind");
        }
    }
    const pre = new Uint32Array([NONE, 0, 1, 0, 3, NONE, 5]);
    const tr = SyntaxTree.fromParents({ parent: pre, kind: new Uint16Array(7) }, { kinds: ["K"] });
    a.deep([...tr.column("end")], [5, 3, 3, 5, 5, 7, 7]);
    a.deep([...tr.column("depth")], [0, 1, 2, 1, 2, 0, 1]);
    a.deep([...tr.column("orig")], [0, 1, 2, 3, 4, 5, 6]);
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([NONE, 1]), kind: new Uint16Array(2) }, { kinds: ["K"] }), Error, "self loop");
    a.throws(() => SyntaxTree.fromParents({ parent: new Uint32Array([2, 0, 1]), kind: new Uint16Array(3) }, { kinds: ["K"] }), Error, "cycle");
});

await t.run();
