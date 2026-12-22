// covers: contract dyna:mmapds.* -- SyntaxTree dual-mode (memory + disk) functional, multi-partition, Parser integration, and adversarial suite
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import { Lexer, Parser } from "dyna:lexparse";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, cleanup } = await initMmapdsMode(rawMmapds, "syntax_tree");
const { SyntaxTree } = mmapds;
const m = describeModule("dyna:mmapds");

function eqArr(t, got, exp) {
    const a = Array.from(got);
    const b = Array.from(exp);
    t.eq(a.length, b.length);
    for (let i = 0; i < b.length; i++)
        t.eq(a[i], b[i]);
}

async function rejects(t, fn) {
    let rej = false;
    try {
        await fn();
    } catch (_) {
        rej = true;
    }
    t.ok(rej);
}

m.test(`SyntaxTree [${mode}] empty tree and closed lifecycle`, async (t) => {
    const empty = new SyntaxTree({ columns: { parent: new Uint32Array(0), kind: new Uint16Array(0) }, kinds: ["Root"] });
    t.eq(empty.size, 0);
    t.eq(empty.roots, 0);
    eqArr(t, empty.kinds, ["Root"]);
    eqArr(t, empty.roles, []);
    eqArr(t, empty.children(), []);
    eqArr(t, empty.ofKind("Root"), []);
    eqArr(t, empty.column("kind"), []);
    t.eq(empty.column("role"), undefined);
    t.eq(empty.column("tok"), undefined);
    t.eq(empty.column("value"), undefined);
    eqArr(t, await empty.subtreesJoin("Root", "Root"), []);
    t.ok(await empty.equals(empty));
    t.throws(() => empty.kind(0));
    t.throws(() => empty.parent(0));
    await rejects(t, () => empty.findInSubtree(0, {}));
    empty.close();
    t.eq(empty.closed, true);
    t.throws(() => empty.size);
    t.throws(() => empty.kind(0));
    await rejects(t, () => empty.verify());
});

m.test(`SyntaxTree [${mode}] scrambled parents, radix order, queries, join, clone`, async (t) => {
    const st = SyntaxTree.fromParents({
        columns: {
            parent: new Uint32Array([2, 0, 0xFFFFFFFF, 2, 0xFFFFFFFF]),
            kind: new Uint16Array([2, 3, 0, 1, 0]),
            role: new Uint8Array([1, 2, 0, 2, 0]),
            order: new Uint32Array([20, 5, 1, 10, 2]),
            tok: new Uint32Array([10, 11, 0, 5, 20]),
            tokEnd: new Uint32Array([15, 12, 16, 9, 25]),
            value: new Uint32Array([200, 300, 100, 150, 400]),
        },
        kinds: ["Root", "A", "B", "Leaf"],
        roles: ["none", "rhs", "lhs"],
    });

    t.eq(st.size, 5);
    t.eq(st.roots, 2);
    eqArr(t, st.column("orig"), [2, 3, 0, 1, 4]);
    eqArr(t, st.column("parent"), [0xFFFFFFFF, 0, 0, 2, 0xFFFFFFFF]);
    eqArr(t, st.column("end"), [4, 2, 4, 4, 5]);
    eqArr(t, st.column("depth"), [0, 1, 1, 2, 0]);
    eqArr(t, st.column("kind"), [0, 1, 2, 3, 0]);
    eqArr(t, st.column("role"), [0, 2, 1, 2, 0]);
    eqArr(t, st.column("tok"), [0, 5, 10, 11, 20]);
    eqArr(t, st.column("tokEnd"), [16, 9, 15, 12, 25]);
    eqArr(t, st.column("value"), [100, 150, 200, 300, 400]);

    t.eq(st.kindName(3), "Leaf");
    t.eq(st.parent(0), -1);
    t.eq(st.parent(3), 2);
    t.eq(st.role(1), 2);
    t.eq(st.value(3), 300);
    t.eq(st.orig(2), 0);
    eqArr(t, st.span(2), [10, 15]);
    eqArr(t, st.children(), [0, 4]);
    eqArr(t, st.children(0), [1, 2]);
    eqArr(t, st.childrenOfKind(0, "B"), [2]);
    t.eq(st.childByRole(0, "lhs"), 1);
    t.eq(st.childByRole(0, "rhs"), 2);
    t.eq(st.childByRole(0, "none"), -1);
    eqArr(t, st.ofKind("Root"), [0, 4]);
    eqArr(t, st.ofKind("Leaf", 0), [3]);
    eqArr(t, st.ofKind("Leaf", 4), []);
    t.eq(st.ancestorOfKind(3, "Root"), 0);
    t.eq(st.ancestorOfKind(3, "A"), -1);
    t.eq(st.nearestAncestorAny(3, ["A", "B", "Root"]), 2);
    t.eq(st.nearestAncestorAny(3, []), -1);
    t.eq(st.isAncestor(0, 3), true);
    t.eq(st.isAncestor(3, 0), false);
    t.eq(st.isAncestor(2, 2), false);

    eqArr(t, await st.findInSubtree(0, { kind: "Leaf" }), [3]);
    eqArr(t, await st.findInSubtree(0, { kind: ["A", "Leaf"], role: "lhs" }), [1, 3]);
    eqArr(t, await st.findInSubtree(0, { kind: ["A", "Leaf"], value: 300 }), [3]);
    eqArr(t, await st.findInSubtree(0, { minDepth: 1, maxDepth: 1 }), [1, 2]);
    eqArr(t, await st.findInSubtree(0, { notUnderKind: "B" }), [0, 1]);
    eqArr(t, await st.findInSubtree(0, { notUnderKind: ["A", "B"] }), [0]);
    eqArr(t, await st.findInSubtree(0, { limit: 2 }), [0, 1]);
    eqArr(t, await st.findInSubtree(0, { kind: [] }), []);
    eqArr(t, await st.findInSubtree(0, { role: [] }), []);

    eqArr(t, await st.subtreesJoin("Root", "Leaf"), [0, 3]);
    eqArr(t, await st.subtreesJoin("Root", "B", { directOnly: true, limit: 1 }), [0, 2]);

    const nest = new SyntaxTree({
        columns: {
            parent: new Uint32Array([0xFFFFFFFF, 0, 1, 2]),
            kind: new Uint16Array([0, 0, 1, 1]),
        },
        kinds: ["Fn", "Call"],
    });
    eqArr(t, await nest.subtreesJoin("Fn", "Call"), [0, 2, 1, 2, 0, 3, 1, 3]);
    eqArr(t, await nest.subtreesJoin("Fn", "Call", { directOnly: true }), [1, 2, 1, 3]);
    eqArr(t, await nest.subtreesJoin("Fn", "Call", { limit: 2 }), [0, 2, 1, 2]);
    nest.close();

    const cp = await st.clone({ partitionSize: 65536 });
    t.ok(await cp.equals(st));
    t.ok(!(await cp.equals("not a tree")));
    t.ok(await st.verify());
    t.ok(await cp.verify());
    cp.close();
    st.close();
});

m.test(`SyntaxTree [${mode}] multi-partition scale, Promise.all, persist and readOnly reopen`, async (t) => {
    const N = 20000;
    const parent = new Uint32Array(N);
    const kind = new Uint16Array(N);
    const role = new Uint8Array(N);
    const value = new Uint32Array(N);
    parent[0] = 0xFFFFFFFF;
    kind[0] = 0;
    for (let i = 1; i < N; i++) {
        if (i <= 100) {
            parent[i] = 0;
            kind[i] = 1;
            role[i] = 1;
        } else {
            parent[i] = ((i - 101) % 100) + 1;
            kind[i] = (i % 5 === 0) ? 3 : 2;
            role[i] = i % 3;
        }
        value[i] = i;
    }
    const big = new SyntaxTree({
        columns: { parent, kind, role, value },
        kinds: ["Program", "Func", "Stmt", "Ident"],
        roles: ["none", "decl", "ref"],
        partitionSize: 65536,
    });
    t.eq(big.size, N);
    t.eq(big.roots, 1);
    t.ok(big.mmapStats().partCount >= 6);
    t.eq(big.ofKind("Func").length, 100);
    let expIdents = 0;
    for (let i = 101; i < N; i++) if (i % 5 === 0) expIdents++;
    t.eq(big.ofKind("Ident").length, expIdents);

    const [f1, f2, j1, eqSelf, ver] = await Promise.all([
        big.findInSubtree(0, { kind: "Ident" }),
        big.findInSubtree(0, { kind: "Ident", role: "ref" }),
        big.subtreesJoin("Func", "Ident", { directOnly: true }),
        big.equals(big),
        big.verify(),
    ]);
    t.eq(f1.length, expIdents);
    t.ok(f2.length > 0 && f2.length < f1.length);
    t.eq(j1.length, expIdents * 2);
    t.eq(eqSelf, true);
    t.eq(ver, true);

    const dir = new Path(mdsTmpPath(`mds_ast_reopen_${mode}`));
    const dclone = await big.clone({ path: dir, partitionSize: 65536 });
    await dclone.persist({ full: true });
    await dclone.compact();
    await dclone.evictCold();
    t.ok(await dclone.verify());
    dclone.close();

    const ro = SyntaxTree.open({ path: dir, readOnly: true });
    t.eq(ro.size, N);
    t.eq(ro.roots, 1);
    t.ok(await ro.equals(big));
    const roJoin = await ro.subtreesJoin("Func", "Ident", { directOnly: true });
    t.eq(roJoin.length, expIdents * 2);
    ro.close();
    fs.removeAll(dir);
    big.close();
});

m.test(`SyntaxTree [${mode}] Parser.parse integration`, async (t) => {
    const lex = new Lexer([
        { name: "WS", pattern: "\\s+", skip: true },
        { name: "NUM", pattern: "[0-9]+" },
        { name: "PLUS", pattern: "\\+" },
    ]);
    const parser = new Parser("expr <- NUM (PLUS NUM)*", lex);
    const res = parser.parse("1 + 2 + 3");
    t.ok(res.tree instanceof rawMmapds.SyntaxTree);
    t.ok(res.tree.size >= 4);
    const nums = await res.tree.findInSubtree(0, { kind: "NUM" });
    t.eq(nums.length, 3);
    res.tree.close();
});

m.test(`SyntaxTree [${mode}] adversarial validation`, async (t) => {
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([1, 0]), kind: new Uint16Array([0, 0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0]), kind: new Uint16Array([0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([99]), kind: new Uint16Array([0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([1]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]), role: new Uint8Array([0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]), tok: new Uint32Array([5]), tokEnd: new Uint32Array([2]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]), tok: new Uint32Array([0]) },
        kinds: ["A"],
    }));
    const sab = new SharedArrayBuffer(4);
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array(sab), kind: new Uint16Array([0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) },
        kinds: ["A"],
        bogusOpt: 1,
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]), bogusCol: new Uint32Array([0]) },
        kinds: ["A"],
    }));
    t.throws(() => new SyntaxTree({
        columns: { parent: new Uint32Array(0), kind: new Uint16Array(0) },
        kinds: [],
    }));
    t.throws(() => new SyntaxTree());
    t.throws(() => new SyntaxTree({ parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) }, { kinds: ["A"] }));

    const t1 = new SyntaxTree({ columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) }, kinds: ["A"] });
    t.throws(() => t1.column("kind\0x"));
    t.throws(() => t1.column("bogus"));
    await rejects(t, () => t1.findInSubtree(0, { bogusSpec: 1 }));
    await rejects(t, () => t1.subtreesJoin("A", "A", { bogusOpt: 1 }));
    t1.close();
});

m.test(`SyntaxTree [${mode}] black-box contracts, subarrays, edge cases, and hijack immunity`, async (t) => {
    // 1. Subarray columns with non-zero byteOffset + 0-length optional columns
    const backing = new ArrayBuffer(64);
    const pView = new Uint32Array(backing, 8, 3);
    pView.set([0xFFFFFFFF, 0, 0]);
    const kView = new Uint16Array(backing, 24, 3);
    kView.set([0, 1, 1]);
    const sub = new SyntaxTree({ columns: { parent: pView, kind: kView }, kinds: ["R", "C"], roles: ["r0", "r1"] });
    t.eq(sub.size, 3);
    eqArr(t, sub.roles, ["r0", "r1"]);
    eqArr(t, sub.children(0), [1, 2]);
    // findInSubtree with role filter on tree without role column returns empty
    eqArr(t, await sub.findInSubtree(0, { role: "r0" }), []);
    // findInSubtree edge cases: limit: 0, minDepth > maxDepth, notUnderKind skips nested strictly below root
    eqArr(t, await sub.findInSubtree(0, { limit: 0 }), []);
    eqArr(t, await sub.findInSubtree(0, { minDepth: 2, maxDepth: 1 }), []);
    eqArr(t, await sub.findInSubtree(0, { notUnderKind: "R" }), [0, 1, 2]);
    eqArr(t, await sub.findInSubtree(0, { notUnderKind: "C" }), [0]);
    // subtreesJoin with outerKind === innerKind and limit: 0
    eqArr(t, await sub.subtreesJoin("C", "C"), []);
    eqArr(t, await sub.subtreesJoin("R", "C", { limit: 0 }), []);
    // Structural equals across scrambled vs preorder parent inputs
    const scr = new SyntaxTree({
        columns: { parent: new Uint32Array([2, 2, 0xFFFFFFFF]), kind: new Uint16Array([1, 1, 0]) },
        kinds: ["R", "C"],
        roles: ["r0", "r1"],
    });
    t.eq(await sub.equals(scr), true);
    const diffKind = new SyntaxTree({
        columns: { parent: new Uint32Array([0xFFFFFFFF, 0, 0]), kind: new Uint16Array([0, 1, 0]) },
        kinds: ["R", "C"],
        roles: ["r0", "r1"],
    });
    t.eq(await sub.equals(diffKind), false);
    diffKind.close();
    // equals against closed SyntaxTree rejects Promise (not sync throw)
    scr.close();
    const eqClosedP = sub.equals(scr);
    t.ok(eqClosedP && typeof eqClosedP.then === "function");
    await rejects(t, () => eqClosedP);

    // 2. Omitted-arg calls throw TypeError (never InternalError: exception lost)
    for (const fn of [
        () => sub.kind(),
        () => sub.parent(),
        () => sub.ofKind(),
        () => sub.ancestorOfKind(0),
        () => sub.isAncestor(0),
        () => sub.childrenOfKind(0),
        () => sub.childByRole(0),
        () => sub.nearestAncestorAny(0),
    ]) {
        let errName = "";
        try { fn(); } catch (e) { errName = e && e.name ? e.name : ""; }
        t.eq(errName, "TypeError");
    }
    // Bad index types: NaN, Infinity, -1, 1.5, 2^32, BigInt
    for (const bad of [NaN, Infinity, -1, 1.5, 4294967296, 0n]) {
        t.throws(() => sub.kind(bad));
    }

    // 3. Strict options on constructor, clone, open, persist
    t.throws(() => new SyntaxTree({ columns: { parent: new Uint32Array(0), kind: new Uint16Array(0) }, kinds: ["A"], ttlMs: 10 }));
    await rejects(t, () => sub.clone({ kinds: ["A"] }));
    await rejects(t, () => sub.persist({ fll: true }));

    // 4. open() against a directory created by a different store kind (BTree) rejects
    const wrongDir = new Path(mdsTmpPath(`mds_ast_wrong_${mode}`));
    const bt = new rawMmapds.BTree({ path: wrongDir });
    bt.set(1, "x");
    await bt.persist();
    bt.close();
    t.throws(() => SyntaxTree.open({ path: wrongDir, readOnly: true }));
    t.throws(() => SyntaxTree.open(wrongDir, { readOnly: true }));
    fs.removeAll(wrongDir);

    // 5. Detached ArrayBuffer column rejected
    const det = new ArrayBuffer(4);
    const detU32 = new Uint32Array(det);
    if (typeof det.transfer === "function") {
        det.transfer();
        t.throws(() => new SyntaxTree({ columns: { parent: detU32, kind: new Uint16Array(1) }, kinds: ["A"] }));
    }

    // 6. Global TypedArray constructor hijack immunity
    const origU32 = globalThis.Uint32Array;
    let hijacked = false;
    try {
        globalThis.Uint32Array = function Fake() { hijacked = true; return {}; };
        const kids = sub.children(0);
        t.eq(hijacked, false);
        t.ok(kids instanceof origU32);
    } finally {
        globalThis.Uint32Array = origU32;
    }

    // 7. DataView accepted by dyna:lexparse Lexer.tokenize and Parser.parse
    const lex = new Lexer([
        { name: "WS", pattern: "\\s+", skip: true },
        { name: "NUM", pattern: "[0-9]+" },
    ]);
    const parser = new Parser("expr <- NUM+", lex);
    const rawBytes = new Uint8Array([0x20, 0x34, 0x32, 0x20, 0x37]);
    const dv = new DataView(rawBytes.buffer, 1, 4);
    const toks = lex.tokenize(dv);
    t.eq(toks.count, 2);
    const pr = parser.parse(dv);
    t.ok(pr.tree instanceof rawMmapds.SyntaxTree);
    pr.tree[Symbol.dispose]();
    t.eq(pr.tree.closed, true);

    sub[Symbol.dispose]();
    t.eq(sub.closed, true);
});

await m.run();
cleanup();
