// covers: dyna:structures.SyntaxTree
// SyntaxTree builds above the fork-join threshold (65536 nodes per worker) go through the injected dyn_par runner
// (src/core/ds builds alone; the binding passes the runner): results must match a JS reference and the serial clone path.
import { SyntaxTree } from "dyna:structures";
import { suite } from "../lib/kit.js";

const t = suite("structures_syntax_tree_parallel");
const NONE = 0xFFFFFFFF;
const KINDS = ["a", "b", "c", "d", "e", "f", "g"];

function build(n, fanout, shuffle) {
    const parent = new Uint32Array(n), kind = new Uint16Array(n);
    const id = new Uint32Array(n);
    for (let i = 0; i < n; i++) id[i] = i;
    if (shuffle) {
        let s = 0x2545F491;
        for (let i = n - 1; i > 0; i--) {
            s ^= s << 13; s ^= s >>> 17; s ^= s << 5; s >>>= 0;
            const j = s % (i + 1), x = id[i]; id[i] = id[j]; id[j] = x;
        }
    }
    for (let r = 0; r < n; r++) {
        parent[id[r]] = r === 0 ? NONE : id[Math.floor((r - 1) / fanout)];
        kind[id[r]] = (r * 7 + (r >>> 5)) % KINDS.length;
    }
    return { parent, kind };
}

for (const [n, fanout, shuffle] of [[300000, 3, false], [300000, 2, true], [1 << 20, 16, true]]) {
    t.test(`n=${n} fanout=${fanout} shuffled=${shuffle}`, (a) => {
        const { parent, kind } = build(n, fanout, shuffle);
        const x = SyntaxTree.fromParents({ parent, kind }, { kinds: KINDS });
        a.eq(x.size, n, "size");
        const want = new Array(KINDS.length).fill(0);
        for (let i = 0; i < n; i++) want[kind[i]]++;
        let total = 0, bad = 0;
        for (let k = 0; k < KINDS.length; k++) {
            const ids = x.ofKind(k);
            a.eq(ids.length, want[k], `ofKind(${k}) count`);
            total += ids.length;
            for (let i = 0; i < ids.length; i++) {
                if (x.kind(ids[i]) !== k) bad++;
                if (i && ids[i] <= ids[i - 1]) bad++;
            }
        }
        a.eq(total, n, "kind lists cover every node");
        a.eq(bad, 0, "kind lists ascending and of the right kind");
        let nest = 0;
        for (let i = 1; i < n; i += 997) {
            const p = x.parent(i);
            if (p < 0 || !(p < i && i < x.end(p))) nest++;
        }
        a.eq(nest, 0, "parents enclose children");
        a.ok(x.clone().equals(x), "serial clone equals the parallel build");
    });
}

await t.run();
