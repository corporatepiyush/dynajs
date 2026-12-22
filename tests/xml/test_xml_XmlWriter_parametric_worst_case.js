// covers: contract dyna:xml.XmlWriter -- malformed documents, entity and depth limits, hostile writer input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import * as X from "dyna:xml";

const t = suite("xml-worst-case-XmlWriter");

t.test("XmlWriter nests to 65536 and no further", (a) => {
    const w = new X.XmlWriter();
    for (let i = 0; i < 65536; i++) w.open("a");
    a.throws(() => w.open("a"), undefined, "65537");
});

t.test("writer and stringify refuse invalid names and options", (a) => {
    for (const name of ["", "1a", "a b", "a>", "a\0", "<", "a/"]) {
        a.throws(() => new X.XmlWriter().open(name), undefined, "open " + JSON.stringify(name));
        a.throws(() => X.xmlStringify({ name, attrs: {}, children: [] }), undefined, "stringify " + JSON.stringify(name));
        a.throws(() => new X.XmlWriter().open("a", { [name]: "v" }), undefined, "attr " + JSON.stringify(name));
    }
    a.throws(() => new X.XmlWriter().close());
    for (const o of [{ indent: 17 }, { indent: -1 }, { bogus: 1 }]) a.throws(() => X.xmlStringify({ name: "a", attrs: {}, children: [] }, o), undefined, JSON.stringify(o));
});

await t.run();
