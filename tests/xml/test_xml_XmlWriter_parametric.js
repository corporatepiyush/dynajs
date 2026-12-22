// covers: contract dyna:xml.XmlWriter -- random trees through stringify, parse, SAX push/pull and XmlWriter
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as X from "dyna:xml";

const t = suite("xml-tree-parametric-XmlWriter");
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

t.test("XmlWriter writes a document that parses to the tree", (a) => {
    for (const node of corpus(102, N)) {
        const w = new X.XmlWriter();
        const emit = (n) => { w.open(n.name, n.attrs); for (const c of n.children) if (typeof c === "string") w.text(c); else emit(c); w.close(); };
        emit(node);
        const s = w.finish();
        a.eq(w.finish(), s, "finish is idempotent");
        a.ok(deepEqual(plain(X.xmlParse(s, { trim: false })), node), s.slice(0, 200));
    }
});

await t.run();
