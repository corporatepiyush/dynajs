import { prompt } from "dyna:term";
import { memoryUsage } from "dyna:sys";

const n = Number(scriptArgs[1] || 4096);
const rounds = Number(scriptArgs[2] || 0);
const labelsOnly = scriptArgs[3] === "labels";
const dirs = ["src", "tests", "tools", "docs", "examples", "build", "lib", "include"];
const exts = ["c", "h", "js", "md", "tsv", "sh"];
const rss = () => Math.round(memoryUsage().peakRss / 1048576);
const make = () => {
    const a = new Array(n);
    for (let i = 0; i < n; i++) a[i] = dirs[i % 8] + "/mod" + ((i * 7) % 97) + "/file-" + i + "." + exts[i % 6];
    return a;
};
const keys = ["s", "sr", "src", "src/", "src/m", "src/m1"];
if (rounds > 0) {
    let r4 = 0;
    for (let r = 0; r < rounds; r++) {
        const a = make();
        if (!labelsOnly) {
            const l = new prompt.List(a);
            for (const k of keys) l.setQuery(k);
        }
        if (r === 3) r4 = rss();
    }
    print("js growth" + (labelsOnly ? " (label array only, no prompt call)" : "") + " N=" + n + " rounds=" + rounds + " rss after 4 rounds " + r4 + "MB, at end " + rss() + "MB");
} else {
    const labels = make();
    const base = rss();
    let t0 = performance.now();
    const l = new prompt.List(labels);
    const build = performance.now() - t0;
    const per = [];
    for (const k of keys) {
        t0 = performance.now();
        l.setQuery(k);
        per.push((performance.now() - t0).toFixed(2));
    }
    t0 = performance.now();
    const f = prompt.fuzzy("smf1", labels, { limit: 20 });
    const fz = performance.now() - t0;
    t0 = performance.now();
    l.setQuery("");
    const clear = performance.now() - t0;
    print("js list N=" + n + " ctor " + build.toFixed(1) + " ms, keystrokes ms [" + per.join(" ") + "], clear " + clear.toFixed(1) + " ms, fuzzy(limit 20) " + fz.toFixed(1) + " ms (" + f.length + " hits), rss " + rss() + "MB (+" + (rss() - base) + "MB over the labels)");
}
