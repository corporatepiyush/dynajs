// A persisted structure is bytes on disk: build one, damage the file every way, open it and use whatever opens.
import { damaged } from "../lib/damage.js";
import * as F from "dyna:file";

const CALLS = ["verify", "has", "get", "contains", "size", "count", "search", "nearest", "neighbors", "bfs", "dfs", "ranges", "entries", "keys", "values", "toArray", "peek", "peekMin", "peekMax",
    "peekFront", "peekBack", "min", "max", "first", "last", "rank", "select", "lookup", "query", "quantile", "cdf", "find", "union", "connected", "estimate", "sum", "rangeSum", "hasPrefix",
    "longestPrefix", "keysWithPrefix", "floor", "ceiling", "range", "lowerBound", "at", "members", "getMany", "lookupMany", "docFreq", "docLength", "suggest", "exportCSR", "locate", "jumpKey",
    "add", "set", "insert", "addNode", "addEdge", "intern", "push", "pushBack", "pushFront", "remove", "delete", "update", "pop", "popBack", "popFront", "popMin", "popMax"];
const ARGS = [[], [0], [1], ["a"], [0, 1], ["a", 1], [[0, 0]], [[0, 0], [9, 9]], [1e9], [-1], ["a", "b", 2]];

async function use(x) {
    for (const name of CALLS) {
        if (typeof x[name] !== "function") continue;
        for (const args of ARGS) {
            try { await x[name](...args); } catch (e) { if (!(e instanceof Error)) throw e; }
        }
    }
}

export async function damagedFile(t, Class, make, fill) {
    const dir = F.makeTempDir("dyna-damage-"), good = new F.Path(dir + "/good.bin"), bad = new F.Path(dir + "/bad.bin");
    t.after(() => F.removeAll(dir));
    const built = make(good);
    await fill(built);
    await built.persist?.({ full: true });
    built.close?.();
    // the structure is a directory of files: damage one at a time, the others stay sound
    const files = F.readDir(String(good)).filter((e) => e.isFile).map((e) => e.name).sort();
    const bytes = new Map(files.map((n) => [n, F.readBytes(good + "/" + n)]));
    F.makeDir(String(bad));
    for (const target of files) {
        const run = async (u) => {
            for (const n of files) F.writeFile(bad + "/" + n, n === target ? u : bytes.get(n));
            const x = Class.open({ path: bad });
            try { await use(x); } finally { x.close?.(); }
        };
        await damaged(t, run, bytes.get(target), { name: Class.name, label: target + ": ", start: false });
    }
    await t.run();
}
