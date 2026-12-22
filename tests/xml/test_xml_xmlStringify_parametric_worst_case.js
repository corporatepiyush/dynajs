// covers: contract dyna:xml.xmlStringify -- malformed documents, entity and depth limits, hostile writer input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import * as X from "dyna:xml";

const t = suite("xml-worst-case-xmlStringify");

t.test("stringify refuses nesting beyond 256 and cycles", (a) => {
    let node = { name: "a", attrs: {}, children: [] };
    for (let i = 0; i < 300; i++) node = { name: "a", attrs: {}, children: [node] };
    a.throws(() => X.xmlStringify(node));
    const cyc = { name: "a", attrs: {}, children: [] };
    cyc.children.push(cyc);
    a.throws(() => X.xmlStringify(cyc), undefined, "cycle");
});

await t.run();
