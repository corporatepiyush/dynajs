// Selector reads node fields through user getters and traps; their exceptions must propagate from every entry point.
import { suite } from "../lib/kit.js";
import { Selector } from "dyna:html";

const t = suite("html-selector-abrupt");
const boom = () => { throw new SyntaxError("node boom"); };
const getter = (key, base) => {
    const o = { ...base };
    delete o[key];
    return Object.defineProperty(o, key, { enumerable: true, get: boom });
};
const node = (over) => ({ type: "element", name: "a", attrs: { class: "x", id: "y" }, children: [], ...over });
const hostile = {
    "name getter": () => getter("name", node()),
    "attrs getter": () => getter("attrs", node()),
    "class getOwnPropertyDescriptor trap": () => node({ attrs: new Proxy({}, { getOwnPropertyDescriptor: boom }) }),
    "class value toString": () => node({ attrs: { class: { toString: boom }, id: { toString: boom } } }),
};
const selectorFor = { "name getter": "a", "attrs getter": ".x", "class getOwnPropertyDescriptor trap": ".x", "class value toString": ".x" };

for (const [label, make] of Object.entries(hostile)) {
    const s = new Selector(selectorFor[label]);
    for (const m of ["matches", "first", "all"]) {
        t.test(label + ": " + m + " propagates", (a) => {
            a.throws(() => s[m](make()), /node boom/);
        });
        if (m !== "matches") t.test(label + " below the root: " + m + " propagates", (a) => {
            a.throws(() => s[m]([node({ name: "div", attrs: {}, children: [make()] })]), /node boom/);
        });
    }
}

t.test("a getter after a match still propagates from all", (a) => {
    const s = new Selector(".x");
    a.throws(() => s.all([node(), node({ attrs: getter("class", {}) }), hostile["attrs getter"]()]), /node boom/);
});

t.test("a children getter propagates", (a) => {
    const s = new Selector("b");
    a.throws(() => s.all([getter("children", node())]), /node boom/);
});

t.test("a second group is not tried after the first one threw", (a) => {
    let reads = 0;
    const n = { type: "element", attrs: {}, children: [] };
    Object.defineProperty(n, "name", { enumerable: true, get() { reads++; throw new SyntaxError("node boom"); } });
    a.throws(() => new Selector("a, b, i").matches(n), /node boom/);
    a.eq(reads, 1);
});

t.test("a revoked proxy as the root is a TypeError", (a) => {
    const { proxy, revoke } = Proxy.revocable([], {});
    revoke();
    a.throws(() => new Selector("a").all(proxy), /revoked/);
});

await t.run();
