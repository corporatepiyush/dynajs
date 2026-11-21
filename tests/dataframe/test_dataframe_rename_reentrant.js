// RENAME runs user getters and Proxy traps; they may append columns ({out}) to the same frame mid-call.
import { suite } from "../lib/kit.js";
import { DataFrame } from "dyna:dataframe";

const t = suite("dataframe-rename-reentrant");
const frame = () => new DataFrame({ a: new Float64Array([-1, 2, -3]) });

t.test("a getter that appends columns, then renames them", (a) => {
    const df = frame(), map = {};
    Object.defineProperty(map, "a", { enumerable: true, get() { for (let i = 0; i < 40; i++) df.ABS("a", { out: "z" + i }); return "renamed"; } });
    for (let i = 0; i < 40; i++) map["z" + i] = "y" + i;
    const cols = df.RENAME(map).TO_COLUMNS();
    a.eq(Object.keys(cols).join(), ["renamed"].concat(Array.from({ length: 40 }, (_, i) => "y" + i)).join());
    a.eq(Array.from(cols.y39).join(), "1,2,3");
});

t.test("an ownKeys trap that appends columns and names none", (a) => {
    const df = frame();
    const map = new Proxy({}, { ownKeys() { for (let i = 0; i < 64; i++) df.ABS("a", { out: "k" + i }); return []; } });
    const cols = df.RENAME(map).TO_COLUMNS();
    a.eq(Object.keys(cols).length, 65);
    a.eq(Object.keys(cols)[64], "k63");
});

t.test("a getter that throws propagates and leaves the frame usable", (a) => {
    const df = frame();
    const map = { get a() { df.ABS("a", { out: "late" }); throw new Error("rename boom"); } };
    a.throws(() => df.RENAME(map), /rename boom/);
    a.eq(Object.keys(df.TO_COLUMNS()).join(), "a,late");
});

await t.run();
