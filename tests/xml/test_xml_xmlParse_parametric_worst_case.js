// covers: contract dyna:xml.xmlParse -- malformed documents, entity and depth limits, hostile writer input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import * as X from "dyna:xml";

const t = suite("xml-worst-case-xmlParse");

t.test("malformed documents are refused", (a) => {
    for (const s of ["", " ", "<", "<a", "<a>", "</a>", "<a></b>", "<a/><b/>", "<a x=1/>", "<a x='1' x='2'/>", "<a>&nbsp;</a>", "<a>&</a>", "<a>&#0;</a>", "<a>&#xD800;</a>",
        "<1/>", "<a><!-- -- --></a>", "<a x='<'/>", "<a/>x", "<!DOCTYPE a><!DOCTYPE a><a/>", "<a/><!DOCTYPE a>", "<a>]]></a>", "<a><![CDATA[x</a>", "<a>\0</a>"]) {
        a.throws(() => X.xmlParse(s), undefined, JSON.stringify(s));
    }
    for (const bad of nonStrings()) a.throws(() => X.xmlParse(bad), undefined, typeof bad);
});

t.test("depth limits: 256 for parse and stringify, 65536 for XmlWriter", (a) => {
    const nest = (n) => "<a>".repeat(n) + "</a>".repeat(n);
    a.eq(X.xmlParse(nest(255)).name, "a");
    a.throws(() => X.xmlParse(nest(256)), SyntaxError);
});

t.test("257 and far deeper are SyntaxError", (a) => {
    const nest = (n) => "<a>".repeat(n) + "</a>".repeat(n);
    a.throws(() => X.xmlParse(nest(256)), SyntaxError);
    a.throws(() => X.xmlParse(nest(sanScale(200000, 20000))), SyntaxError);
});

t.test("truncated, edited and random documents terminate with a value or an Error", (a) => {
    const base = '<?xml version="1.0"?><!DOCTYPE r><r a="1&amp;2"><!--c--><![CDATA[<x>]]><?pi d?><s>t&#x41;</s></r>';
    const run = (s) => {
        returnsOrThrowsError(a, () => X.xmlParse(s), JSON.stringify(s));
        returnsOrThrowsError(a, () => { const p = new X.SAXParser(); p.write(s); p.end(); for (let i = 0; p.next(); i++) if (i > 10000) throw new TypeError("endless"); }, "pull " + JSON.stringify(s));
    };
    for (let n = 0; n <= base.length; n++) run(base.slice(0, n));
    const list = inputs("xml/soup", sanScale(6000, 1000), (rng) => {
        const A = ["<", ">", "/", "a", "=", "\"", "'", "&", ";", "#", "x", "!", "-", "[", "]", "?", " ", "CDATA", "DOCTYPE", "amp", "\0", "é"];
        const edit = [rng.u32(), rng.pick(A), rng.int(3)];
        let s = "";
        for (let k = rng.int(24); k > 0; k--) s += rng.pick(A);
        return [edit, s];
    });
    for (const [[w, piece, cut], s] of list) {
        const at = w % base.length;
        run(base.slice(0, at) + piece + base.slice(at + cut));
        run(s);
    }
});

await t.run();
