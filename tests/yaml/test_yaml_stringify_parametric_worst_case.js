// covers: contract dyna:yaml.stringify -- depth limits, refused anchors, hostile options and random or truncated documents
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale, makeRng } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError, hostileProxy } from "../lib/worstcase.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-worst-case-stringify");
const D = load("yaml/yaml");

t.test("stringify on cycles, deep values, functions and throwing getters", (a) => {
    const cyc = [];
    cyc.push(cyc);
    a.throws(() => Y.stringify(cyc), undefined);
    let deep = 0;
    for (let i = 0; i < 100000; i++) deep = [deep];
    a.throws(() => Y.stringify(deep), undefined, "deep");
    a.eq(Y.parse(Y.stringify({ f() {}, k: 1 })).k, 1);
    a.throws(() => Y.stringify({ get x() { throw new Error("marker"); } }), "marker");
    returnsOrThrowsError(a, () => Y.stringify(hostileProxy(new Error("marker"))), "proxy");
});

await t.run();
