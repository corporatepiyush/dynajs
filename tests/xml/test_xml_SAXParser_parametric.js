// covers: contract dyna:xml.SAXParser -- random trees through stringify, parse, SAX push/pull and XmlWriter
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:xml";

const t = suite("xml-tree-parametric-SAXParser");
const NAMES = ["a", "b", "item", "x-y", "n.s", "_u", "ns:tag", "é", "A1"];
const CHARS = ["a", "b", " ", "<", ">", "&", "\"", "'", "]]>", "é", "中", "😀", "\n", "\t", "=", "/", "-->", "?>"];
const str = (rng, n) => { let s = ""; for (let k = rng.int(n); k > 0; k--) s += rng.pick(CHARS); return s; };
function tree(rng, d = 0) {
    const attrs = {};
    for (let k = rng.int(4); k > 0; k--) attrs[rng.pick(NAMES)] = str(rng, 8).replace(/[\n\t]/g, " ");
    const children = [];
    for (let k = d > 3 ? 0 : rng.int(5); k > 0; k--) {
        if (rng.bool()) children.push(tree(rng, d + 1));
        else if (typeof children.at(-1) !== "string") { const s = str(rng, 10); if (s) children.push(s); }
    }
    return { name: rng.pick(NAMES), attrs, children };
}
const plain = (n) => (typeof n === "string" ? n : { name: n.name, attrs: { ...n.attrs }, children: n.children.map(plain) });
const events = (n, out) => {
    out.push(["open", n.name, { ...n.attrs }]);
    for (const c of n.children) if (typeof c === "string") out.push(["text", c]); else events(c, out);
    out.push(["close", n.name]);
    return out;
};
const merge = (list) => list.reduce((o, e) => { if (e[0] === "text" && o.at(-1)?.[0] === "text") o.at(-1)[1] += e[1]; else o.push(e); return o; }, []);
const corpus = (which, n) => inputs("xml/trees_" + which, n, (rng) => tree(rng));
const N = sanScale(1500, 300);

t.test("SAX push and pull see the same events under any chunking", (a) => {
    const enc = new TextEncoder();
    const chunks = inputs("xml/chunkings", sanScale(500, 100), (rng, i) => Array.from({ length: 64 }, () => 1 + rng.int(i % 4 ? 40 : 1)));
    for (const [i, node] of corpus(104, sanScale(500, 100)).entries()) {
        const bytes = enc.encode(X.xmlStringify(node)), want = merge(events(node, []));
        const push = [];
        const p = new X.SAXParser({ trim: false, onOpen: (n, at) => push.push(["open", n, { ...at }]), onClose: (n) => push.push(["close", n]), onText: (x) => push.push(["text", x]) });
        const pull = [], q = new X.SAXParser();
        const drain = () => { for (let e; (e = q.next()); ) pull.push(e.event === "open" ? ["open", e.name, { ...e.attrs }] : e.event === "close" ? ["close", e.name] : [e.event, e.text]); };
        for (let at = 0, turn = 0; at < bytes.length; ) {
            const n = chunks[i][turn++ % 64];
            p.write(bytes.subarray(at, at + n)); q.write(bytes.subarray(at, at + n)); drain();
            at += n;
        }
        p.end(); q.end(); drain();
        a.ok(deepEqual(merge(push), want), "push " + i);
        a.ok(deepEqual(merge(pull), want), "pull " + i);
    }
});

await t.run();
