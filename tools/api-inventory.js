// tools/api-inventory.js: counts every public name of the dyna:* modules and the extensions that the test, example and fuzz corpus mentions, and which are in adversarial tests.
// Usage: ./dynajs tools/api-inventory.js [--json | --uncovered]   (from the repository root: it reads tools/modules.tsv; the table is the default output)
import { readDirNames, readOrNull } from "../tests/lib/sysio.js";

const MANIFEST = readOrNull("tools/modules.tsv");
if (MANIFEST === null) throw new Error("api-inventory: run from the repository root (tools/modules.tsv)");
const MODULES = MANIFEST.split("\n").map((l) => l.split("\t")).filter((c) => c[1] === "module")
    .flatMap((c) => c[2].split(" ").filter(Boolean).map((e) => e.replace(/^dyna:/, "")));

const EXT_HOSTS = [
    ["String", String], ["Array", Array], ["Number", Number],
    ["Object", Object], ["Math", Math], ["Date", Date],
    ["Promise", Promise], ["RegExp", RegExp], ["Map", Map], ["Set", Set],
];

const SKIP = new Set([
    "constructor", "length", "name", "prototype", "caller", "arguments",
    "__proto__", "toString", "valueOf", "toLocaleString",
]);

function isPlainObject(v) {
    return v !== null && typeof v === "object";
}

function ownNames(obj, depth) {
    const out = [];
    let seen = new Set();
    let o = obj, d = 0;
    while (o && o !== Object.prototype && o !== Function.prototype && d < (depth || 4)) {
        for (const n of Object.getOwnPropertyNames(o)) {
            if (SKIP.has(n) || seen.has(n)) continue;
            seen.add(n);
            out.push(n);
        }
        o = Object.getPrototypeOf(o);
        d++;
    }
    return out;
}

function kindOf(container, name) {
    let d;
    try {
        d = Object.getOwnPropertyDescriptor(container, name);
    } catch (e) {
        return "unknown";
    }
    if (!d) return "unknown";
    if (d.get || d.set) return "accessor";
    if (typeof d.value === "function") return "function";
    return "value";
}

const entries = [];

function addClass(mod, className, ctor) {
    for (const n of Object.getOwnPropertyNames(ctor)) {
        if (SKIP.has(n)) continue;
        entries.push({
            module: mod, symbol: className + "." + n,
            kind: "static-" + kindOf(ctor, n), id: n,
        });
    }
    const proto = ctor.prototype;
    if (!proto) return;
    for (const n of ownNames(proto)) {
        entries.push({
            module: mod, symbol: className + ".prototype." + n,
            kind: kindOf(proto, n), id: n,
        });
    }
}

async function collectModules() {
    const missing = [];
    for (const m of MODULES) {
        let ns;
        try {
            ns = await import("dyna:" + m);
        } catch (e) {
            missing.push(m);
            continue;
        }
        for (const name of Object.getOwnPropertyNames(ns)) {
            if (name === "default" || name === "__esModule") continue;
            let v;
            try { v = ns[name]; } catch (e) { continue; }
            const isClass = typeof v === "function" && v.prototype &&
                  Object.getOwnPropertyNames(v.prototype).length > 1;
            if (isClass) {
                addClass("dyna:" + m, name, v);
                entries.push({ module: "dyna:" + m, symbol: name,
                               kind: "class", id: name });
            } else if (typeof v === "function") {
                entries.push({ module: "dyna:" + m, symbol: name,
                               kind: "function", id: name });
            } else if (isPlainObject(v)) {
                entries.push({ module: "dyna:" + m, symbol: name,
                               kind: "namespace", id: name });
                for (const sub of ownNames(v, 2)) {
                    entries.push({ module: "dyna:" + m, symbol: name + "." + sub,
                                   kind: kindOf(v, sub), id: sub });
                }
            } else {
                entries.push({ module: "dyna:" + m, symbol: name,
                               kind: "value", id: name });
            }
        }
    }
    return missing;
}

function collectExtensions() {
    for (const [hostName, host] of EXT_HOSTS) {
        for (const n of Object.getOwnPropertyNames(host)) {
            if (SKIP.has(n)) continue;
            entries.push({ module: "ext:" + hostName, symbol: hostName + "." + n,
                           kind: "static-" + kindOf(host, n), id: n });
        }
        const proto = host.prototype;
        if (!proto) continue;
        for (const n of Object.getOwnPropertyNames(proto)) {
            if (SKIP.has(n)) continue;
            entries.push({
                module: "ext:" + hostName,
                symbol: hostName + ".prototype." + n,
                kind: kindOf(proto, n), id: n,
            });
        }
    }
}

function loadCorpus() {
    const dirs = ["tests", "examples", "fuzz"];
    let text = "";
    let files = 0;
    for (const d of dirs) {
        const names = readDirNames(d);
        if (!names.length) continue;
        for (const n of names) {
            if (n === "." || n === "..") continue;
            if (!/\.(js|mjs|c|h|py|sh)$/.test(n)) continue;
            const body = readOrNull(d + "/" + n);
            if (body === null) continue;
            text += body + "\n";
            files++;
        }
    }
    return { text, files };
}

const ADVERSARIAL = /pentest|traversal|attack|adversar|malicious|smuggl|bomb|overflow|fuzz/i;

function loadAdversarialCorpus() {
    const dirs = ["tests", "fuzz"];
    let text = "";
    const files = [];
    for (const d of dirs) {
        const names = readDirNames(d);
        if (!names.length) continue;
        for (const n of names) {
            if (!/\.(js|mjs|c|py)$/.test(n)) continue;
            const body = readOrNull(d + "/" + n);
            if (body === null) continue;
            if (ADVERSARIAL.test(n) || ADVERSARIAL.test(body.slice(0, 2000))) {
                text += body + "\n";
                files.push(d + "/" + n);
            }
        }
    }
    return { text, files };
}

function standardNames() {
    const std262 = new Map();
    for (const [hostName] of EXT_HOSTS) {
        const set = new Set();
        std262.set(hostName, set);
        for (const p of ["test262/test/built-ins/" + hostName,
                         "test262/test/built-ins/" + hostName + "/prototype"]) {
            const names = readDirNames(p);
            if (!names.length) continue;
            for (const n of names) {
                if (n === "." || n === ".." || /\.js$/.test(n)) continue;
                set.add(n);
            }
        }
    }
    return std262;
}

const STAGE3_DOCUMENTED = new Set(["getOrInsert", "getOrInsertComputed"]);

function mentions(corpus, id) {
    let from = 0;
    for (;;) {
        const i = corpus.indexOf(id, from);
        if (i < 0) return false;
        const before = i === 0 ? "" : corpus[i - 1];
        const after = corpus[i + id.length] || "";
        if (!/[A-Za-z0-9_$]/.test(before) && !/[A-Za-z0-9_$]/.test(after))
            return true;
        from = i + 1;
    }
}

const args = scriptArgs.slice(1);
const wantJson = args.includes("--json");
const wantUncovered = args.includes("--uncovered");

const missing = await collectModules();
collectExtensions();

const corpus = loadCorpus();
const adv = loadAdversarialCorpus();

const std262 = standardNames();
for (const e of entries) {
    e.tested = mentions(corpus.text, e.id);
    e.adversarial = mentions(adv.text, e.id);
    e.standard = e.module.startsWith("ext:") &&
                 !STAGE3_DOCUMENTED.has(e.id) &&
                 (std262.get(e.module.slice(4))?.has(e.id) ?? false);
}

const byModule = new Map();
for (const e of entries) {
    let r = byModule.get(e.module);
    if (!r) {
        r = { module: e.module, total: 0, tested: 0, adversarial: 0, gaps: [] };
        byModule.set(e.module, r);
    }
    if (e.standard) { r.standard = (r.standard || 0) + 1; continue; }
    r.total++;
    if (e.tested) r.tested++; else r.gaps.push(e.symbol);
    if (e.adversarial) r.adversarial++;
}

if (wantJson) {
    console.log(JSON.stringify({
        generated_from: "binary",
        modules_missing: missing,
        corpus_files: corpus.files,
        adversarial_files: adv.files,
        entries,
        rollup: [...byModule.values()],
    }, null, 1));
} else if (wantUncovered) {
    for (const r of [...byModule.values()].sort((a, b) => b.gaps.length - a.gaps.length)) {
        if (!r.gaps.length) continue;
        console.log("\n" + r.module + "  (" + r.gaps.length + " unreferenced)");
        for (const g of r.gaps) console.log("   " + g);
    }
} else {
    const pad = (s, n) => String(s).padEnd(n);
    console.log("corpus: " + corpus.files + " test/example/fuzz files, " +
                adv.files.length + " adversarial");
    if (missing.length)
        console.log("modules not in this build: " + missing.join(" "));
    console.log("");
    console.log(pad("module", 20) + pad("names", 7) + pad("tested", 8) +
                pad("adversarial", 13) + "gaps");
    console.log("-".repeat(62));
    let T = 0, C = 0, A = 0;
    for (const r of [...byModule.values()].sort((a, b) => a.module < b.module ? -1 : 1)) {
        T += r.total; C += r.tested; A += r.adversarial;
        console.log(pad(r.module, 20) + pad(r.total, 7) + pad(r.tested, 8) +
                    pad(r.adversarial, 13) + (r.total - r.tested));
    }
    console.log("-".repeat(62));
    console.log(pad("TOTAL", 20) + pad(T, 7) + pad(C, 8) + pad(A, 13) + (T - C));
    console.log("\nadversarial coverage: " + A + "/" + T +
                " (" + (100 * A / T).toFixed(1) + "%)");
}
