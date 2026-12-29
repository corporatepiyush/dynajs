// tools/ci-affected.js -- Compute affected DynaJS modules, reverse dependencies, and CI test subsets from a git diff.
// Usage: ./dynajs tools/ci-affected.js [--base REF] [--head REF] [--files A,B] [--full] [--json] [--github-output PATH] [--summary PATH]
//        ./dynajs tools/ci-affected.js --write-csv [PATH] | --check-csv [PATH] | --selftest
//        node tools/ci-affected.js [--base REF] [--head REF] [--json] [--github-output PATH] [--summary PATH]
//
// Works identically under both ./dynajs (local/post-build) and node (GitHub Actions pre-build plan job).
// Derives the exact module dependency graph dynamically from tools/modules.tsv, C #include edges across src/,
// JS dyna:* imports and `// covers:` headers across tests/, and C target recipes in tests/ctest/run.sh.

const IS_DYNA = typeof globalThis.scriptArgs !== "undefined";

async function makeRuntime() {
    if (IS_DYNA) {
        const fileMod = await import("dyna:file");
        const sysMod = await import("dyna:sys");
        const posixMod = await import("dyna:posix");
        return {
            argv: globalThis.scriptArgs.slice(1),
            cwd: () => sysMod.cwd(),
            exit: (c) => sysMod.exit(c),
            print: (s) => globalThis.print(s),
            err: (s) => posixMod.write(2, new TextEncoder().encode(String(s) + "\n")),
            exists: (p) => { try { fileMod.stat(p); return true; } catch { return false; } },
            isDir: (p) => { try { return (fileMod.stat(p).mode & posixMod.S_IFMT) === posixMod.S_IFDIR; } catch { return false; } },
            mkdirP: (p) => { try { fileMod.makeDir(p, { recursive: true }); } catch { } },
            readText: (p) => { try { return fileMod.readFile(p); } catch { return null; } },
            writeText: (p, s) => fileMod.writeFile(p, s),
            appendText: (p, s) => {
                const prev = (() => { try { return fileMod.readFile(p); } catch { return ""; } })();
                fileMod.writeFile(p, prev + s);
            },
            readDir: (p) => {
                try {
                    return fileMod.readDir(p).map((e) => (typeof e === "string" ? e : e.name)).filter(Boolean);
                } catch {
                    return [];
                }
            },
            exec: (cmd, args) => {
                const r = sysMod.exec(cmd, args, { maxBuffer: 64 << 20 });
                return { code: r.code, out: String(r.stdout || ""), err: String(r.stderr || "") };
            },
        };
    }
    const fs = await import("node:fs");
    const cp = await import("node:child_process");
    return {
        argv: process.argv.slice(2),
        cwd: () => process.cwd(),
        exit: (c) => process.exit(c),
        print: (s) => process.stdout.write(String(s) + "\n"),
        err: (s) => process.stderr.write(String(s) + "\n"),
        exists: (p) => fs.existsSync(p),
        isDir: (p) => { try { return fs.statSync(p).isDirectory(); } catch { return false; } },
        mkdirP: (p) => { fs.mkdirSync(p, { recursive: true }); },
        readText: (p) => { try { return fs.readFileSync(p, "utf8"); } catch { return null; } },
        writeText: (p, s) => fs.writeFileSync(p, s, "utf8"),
        appendText: (p, s) => fs.appendFileSync(p, s, "utf8"),
        readDir: (p) => { try { return fs.readdirSync(p); } catch { return []; } },
        exec: (cmd, args) => {
            const r = cp.spawnSync(cmd, args, { encoding: "utf8", maxBuffer: 64 << 20 });
            return { code: r.status == null ? 1 : r.status, out: r.stdout || "", err: r.stderr || "" };
        },
    };
}

function normPath(p) {
    const parts = String(p || "").replace(/\\/g, "/").split("/");
    const out = [];
    for (const seg of parts) {
        if (!seg || seg === ".") continue;
        if (seg === "..") { if (out.length) out.pop(); continue; }
        out.push(seg);
    }
    return out.join("/");
}

function dirOf(p) {
    const i = p.lastIndexOf("/");
    return i < 0 ? "" : p.slice(0, i);
}

function walkFiles(rt, dir, out, skipDirs) {
    const entries = rt.readDir(dir);
    entries.sort();
    for (const name of entries) {
        if (!name || name === "." || name === "..") continue;
        if (skipDirs && skipDirs.has(name)) continue;
        const full = dir ? dir + "/" + name : name;
        if (rt.isDir(full)) walkFiles(rt, full, out, skipDirs);
        else out.push(full);
    }
}

function globToRegex(pat) {
    let re = "^";
    let i = 0;
    while (i < pat.length) {
        const c = pat[i];
        if (c === "*") { re += "[^/]*"; i++; }
        else if (c === "{") {
            const end = pat.indexOf("}", i + 1);
            if (end > i) {
                const alts = pat.slice(i + 1, end).split(",").map((s) => s.replace(/[.+^$()|[\]\\]/g, "\\$&"));
                re += "(?:" + alts.join("|") + ")";
                i = end + 1;
            } else { re += "\\{"; i++; }
        } else if (".+^$()|[]\\?".includes(c)) { re += "\\" + c; i++; }
        else { re += c; i++; }
    }
    return new RegExp(re + "$");
}

function expandSpecEntries(entries, allSrcFiles) {
    const includes = [];
    const excludes = [];
    for (const raw of entries) {
        if (!raw) continue;
        const clean = raw.split("@")[0];
        if (clean.startsWith("!")) excludes.push(globToRegex(clean.slice(1)));
        else includes.push(clean);
    }
    const matched = new Set();
    for (const inc of includes) {
        if (inc.endsWith("/")) {
            for (const f of allSrcFiles) if (f.startsWith(inc)) matched.add(f);
        } else if (inc.includes("*") || inc.includes("{")) {
            const re = globToRegex(inc);
            for (const f of allSrcFiles) if (re.test(f)) matched.add(f);
        } else {
            matched.add(inc);
        }
    }
    for (const ex of excludes) {
        for (const f of [...matched]) if (ex.test(f)) matched.delete(f);
    }
    return matched;
}

function matchesSpecEntries(entries, filePath) {
    let ok = false;
    for (const raw of entries) {
        if (!raw) continue;
        const clean = raw.split("@")[0];
        if (clean.startsWith("!")) continue;
        if (clean.endsWith("/")) {
            if (filePath.startsWith(clean)) ok = true;
        } else if (clean.includes("*") || clean.includes("{")) {
            if (globToRegex(clean).test(filePath)) ok = true;
        } else if (filePath === clean || (clean.endsWith(".c") && filePath === clean.slice(0, -2) + ".h")) {
            ok = true;
        }
    }
    if (!ok) return false;
    for (const raw of entries) {
        if (!raw) continue;
        const clean = raw.split("@")[0];
        if (clean.startsWith("!") && globToRegex(clean.slice(1)).test(filePath)) return false;
    }
    return true;
}

function parseModulesTsv(text) {
    const lines = text.split("\n").filter((l) => l.trim() && !l.startsWith("#"));
    const header = lines.shift().split("\t");
    const want = ["module", "kind", "exports", "src", "kits", "pkg", "deps", "tests", "description"];
    if (header.join(",") !== want.join(",")) {
        throw new Error("tools/modules.tsv header mismatch: got " + header.join(","));
    }
    const mods = new Map();
    const exportToMod = new Map();
    const testDirToMod = new Map();
    for (const line of lines) {
        const c = line.split("\t");
        if (c.length !== want.length) throw new Error("tools/modules.tsv bad column count for " + c[0]);
        const words = (s) => s.split(" ").filter(Boolean);
        const m = {
            name: c[0],
            kind: c[1],
            exports: words(c[2]),
            src: words(c[3]),
            kits: words(c[4]),
            pkg: words(c[5]),
            deps: words(c[6]),
            tests: words(c[7]),
            description: c[8],
        };
        mods.set(m.name, m);
        for (const ex of m.exports) {
            exportToMod.set(ex, m.name);
            if (ex.startsWith("dyna:")) exportToMod.set(ex.slice(5), m.name);
        }
        for (const td of m.tests) testDirToMod.set(td.replace(/\/+$/, ""), m.name);
    }
    if (mods.has("crypto") && !testDirToMod.has("tests/hash")) testDirToMod.set("tests/hash", "crypto");
    return { mods, exportToMod, testDirToMod };
}

function resolveInclude(fromFile, incName, srcFileSet) {
    const fromDir = dirOf(fromFile);
    const candidates = [
        fromDir ? normPath(fromDir + "/" + incName) : normPath(incName),
        normPath("src/" + incName),
        normPath(incName),
    ];
    for (const c of candidates) if (srcFileSet.has(c)) return c;
    return null;
}

function parseIncludes(text) {
    const out = [];
    const re = /^\s*#\s*include\s*"([^"]+)"/gm;
    let m;
    while ((m = re.exec(text)) !== null) out.push(m[1]);
    return out;
}

function addToMapSet(map, key, val) {
    let s = map.get(key);
    if (!s) map.set(key, s = new Set());
    s.add(val);
}

function discoverJsSuites(rt) {
    const knownUnrun = new Set();
    const kuText = rt.readText("tests/known-unrun.txt") || "";
    for (const line of kuText.split("\n")) {
        const t = line.trim();
        if (!t || t.startsWith("#")) continue;
        knownUnrun.add(t.split("\t")[0]);
    }
    const all = [];
    walkFiles(rt, "tests", all, new Set(["lib", "corpus", "ref", "sdl", "ui", "raylib", "uring", "agent", "ctest", "runner-selftest"]));
    const suites = [];
    const blackbox = [];
    for (const f of all) {
        if (!f.endsWith(".js")) continue;
        const base = f.slice(f.lastIndexOf("/") + 1);
        if (base.endsWith("_child.js")) continue;
        if (f.startsWith("tests/blackbox/bb_")) {
            blackbox.push(f);
        }
        if (!(base.startsWith("test_") || base.startsWith("bb_"))) continue;
        if (knownUnrun.has(f)) continue;
        suites.push(f);
    }
    suites.sort();
    blackbox.sort();
    return { suites, blackbox };
}

function isProbeTarget(name) {
    return (
        name.endsWith("-isweep") ||
        name.endsWith("-oomsweep") ||
        name.endsWith("-oom") ||
        name.includes("-oom-") ||
        name.startsWith("test-oom-") ||
        name.endsWith("-alloc-fault") ||
        name.endsWith("churn") ||
        name.includes("initfail")
    );
}

function parseCtestRunSh(text) {
    const parseWordList = (varName) => {
        const re = new RegExp("^" + varName + '="([\\s\\S]*?)"', "m");
        const m = re.exec(text);
        if (!m) return [];
        return m[1].split(/\s+/).filter(Boolean);
    };
    const allTargets = parseWordList("TARGETS");
    const sanTargets = parseWordList("SAN_TARGETS");
    const sanSet = new Set(sanTargets);
    const regularTargets = allTargets.filter((t) => !isProbeTarget(t));
    const probeTargets = allTargets.filter((t) => isProbeTarget(t));

    const recipes = new Map();
    const lines = text.split("\n");
    let cur = null;
    let buf = [];
    for (const line of lines) {
        const open = /^  ([a-z0-9][a-z0-9_|-]*)\)\s*(.*)$/.exec(line);
        if (open) {
            cur = open[1].split("|");
            buf = [open[2]];
            if (open[2].includes(";;")) {
                for (const name of cur) recipes.set(name, buf.join("\n"));
                cur = null;
                buf = [];
            }
            continue;
        }
        if (cur) {
            buf.push(line);
            if (/;;\s*$/.test(line)) {
                for (const name of cur) recipes.set(name, buf.join("\n"));
                cur = null;
                buf = [];
            }
        }
    }
    return { allTargets, regularTargets, probeTargets, sanTargets, sanSet, recipes };
}

function buildGraph(rt) {
    const modText = rt.readText("tools/modules.tsv");
    if (!modText) throw new Error("cannot read tools/modules.tsv (run from repository root)");
    const { mods, exportToMod, testDirToMod } = parseModulesTsv(modText);

    const allSrcFiles = [];
    walkFiles(rt, "src", allSrcFiles, new Set(["fuzz", "compat"]));
    const srcFileSet = new Set(allSrcFiles);

    const fileToModules = new Map();
    const modToFiles = new Map();
    const modToDirectSrc = new Map();
    const modToKits = new Map();
    const kitFileToModules = new Map();

    for (const m of mods.values()) {
        modToFiles.set(m.name, new Set());
        modToDirectSrc.set(m.name, new Set());
        modToKits.set(m.name, new Set());

        const srcMatched = expandSpecEntries(m.src, allSrcFiles);
        const kitMatched = expandSpecEntries(m.kits, allSrcFiles);

        for (const ex of m.exports) {
            if (!ex.startsWith("dyna:")) continue;
            const dtsDir = "src/modules/" + ex.slice(5) + "/";
            for (const f of allSrcFiles) if (f.startsWith(dtsDir)) srcMatched.add(f);
        }
        const modDir = "src/modules/" + m.name + "/";
        for (const f of allSrcFiles) if (f.startsWith(modDir)) srcMatched.add(f);

        for (const f of [...srcMatched]) {
            if (f.endsWith(".c")) {
                const h = f.slice(0, -2) + ".h";
                if (srcFileSet.has(h)) srcMatched.add(h);
            }
        }
        for (const f of [...kitMatched]) {
            if (f.endsWith(".c")) {
                const h = f.slice(0, -2) + ".h";
                if (srcFileSet.has(h)) kitMatched.add(h);
            }
        }

        for (const f of srcMatched) {
            addToMapSet(fileToModules, f, m.name);
            modToFiles.get(m.name).add(f);
            modToDirectSrc.get(m.name).add(f);
        }
        for (const f of kitMatched) {
            addToMapSet(fileToModules, f, m.name);
            modToFiles.get(m.name).add(f);
            modToKits.get(m.name).add(f);
            addToMapSet(kitFileToModules, f, m.name);
        }
    }

    const includes = new Map();
    const revIncludes = new Map();
    for (const f of allSrcFiles) {
        if (!/\.(c|h|inc)$/.test(f)) continue;
        const txt = rt.readText(f);
        if (!txt) continue;
        for (const inc of parseIncludes(txt)) {
            const target = resolveInclude(f, inc, srcFileSet);
            if (!target) continue;
            addToMapSet(includes, f, target);
            addToMapSet(revIncludes, target, f);
        }
    }

    function revIncludeClosure(startFile) {
        const seen = new Set([startFile]);
        const q = [startFile];
        while (q.length) {
            const cur = q.shift();
            for (const nxt of revIncludes.get(cur) || []) {
                if (!seen.has(nxt)) { seen.add(nxt); q.push(nxt); }
            }
        }
        return seen;
    }

    function includeClosure(startFile) {
        const seen = new Set([startFile]);
        const q = [startFile];
        while (q.length) {
            const cur = q.shift();
            for (const nxt of includes.get(cur) || []) {
                if (!seen.has(nxt)) { seen.add(nxt); q.push(nxt); }
            }
        }
        return seen;
    }

    const headerOwnerCache = new Map();
    for (const f of allSrcFiles) {
        if (!f.endsWith(".h")) continue;
        if (fileToModules.has(f)) {
            headerOwnerCache.set(f, new Set(fileToModules.get(f)));
            continue;
        }
        const clos = revIncludeClosure(f);
        const owners = new Set();
        let touchesCore = false;
        for (const cf of clos) {
            if (cf === f) continue;
            const ms = fileToModules.get(cf);
            if (ms && ms.size) {
                for (const mn of ms) owners.add(mn);
            } else if (cf.endsWith(".c")) {
                touchesCore = true;
            }
        }
        if (!touchesCore && owners.size > 0) headerOwnerCache.set(f, owners);
    }

    const directDeps = new Map();
    const reverseDeps = new Map();
    for (const name of mods.keys()) {
        directDeps.set(name, new Set());
        reverseDeps.set(name, new Set());
    }
    for (const m of mods.values()) {
        for (const d of m.deps) {
            directDeps.get(m.name).add(d);
            reverseDeps.get(d).add(m.name);
        }
    }

    for (const [mName, srcFiles] of modToDirectSrc) {
        for (const sf of srcFiles) {
            for (const hdr of includeClosure(sf)) {
                if (hdr === sf) continue;
                const hdrMods = fileToModules.get(hdr);
                if (!hdrMods) continue;
                for (const depMod of hdrMods) {
                    if (depMod === mName) continue;
                    const depDirect = modToDirectSrc.get(depMod);
                    if (depDirect && depDirect.has(hdr)) {
                        directDeps.get(mName).add(depMod);
                        reverseDeps.get(depMod).add(mName);
                    }
                }
            }
        }
    }

    function transitiveReverseDeps(startMods) {
        const out = new Set(startMods);
        const q = [...startMods];
        while (q.length) {
            const cur = q.shift();
            for (const dep of reverseDeps.get(cur) || []) {
                if (!out.has(dep)) { out.add(dep); q.push(dep); }
            }
        }
        return out;
    }

    const { suites: jsSuites, blackbox: bbSuites } = discoverJsSuites(rt);
    const modToJsSuites = new Map();
    const modToBlackbox = new Map();
    const fileToCoversSuites = new Map();
    for (const name of mods.keys()) {
        modToJsSuites.set(name, new Set());
        modToBlackbox.set(name, new Set());
    }

    const dynaRe = /dyna:([a-z0-9_-]+)/g;
    const coversFileRe = /\bc:([A-Za-z0-9_./-]+)/g;
    for (const s of jsSuites) {
        const parts = s.split("/");
        const topTestDir = parts.length >= 2 ? parts[0] + "/" + parts[1] : "";
        const dirMod = testDirToMod.get(topTestDir);
        const suiteMods = new Set();
        if (dirMod) suiteMods.add(dirMod);

        const txt = rt.readText(s) || "";
        const head = txt.split("\n", 10).join("\n");
        let cm;
        while ((cm = coversFileRe.exec(head)) !== null) {
            addToMapSet(fileToCoversSuites, normPath(cm[1]), s);
        }
        let dm;
        while ((dm = dynaRe.exec(txt)) !== null) {
            const mName = exportToMod.get(dm[1]);
            if (mName) suiteMods.add(mName);
        }
        if (s.startsWith("tests/blackbox/bb_")) {
            const stem = s.slice("tests/blackbox/bb_".length, -3);
            const mName = exportToMod.get(stem) || (mods.has(stem) ? stem : null);
            if (mName) suiteMods.add(mName);
        }
        for (const mn of suiteMods) {
            modToJsSuites.get(mn).add(s);
            if (s.startsWith("tests/blackbox/bb_")) modToBlackbox.get(mn).add(s);
        }
    }

    const ctestText = rt.readText("tests/ctest/run.sh") || "";
    const ctest = parseCtestRunSh(ctestText);
    const modToCtests = new Map();
    const modToSan = new Map();
    const modToProbes = new Map();
    const fileToCtests = new Map();
    for (const name of mods.keys()) {
        modToCtests.set(name, new Set());
        modToSan.set(name, new Set());
        modToProbes.set(name, new Set());
    }

    const cPathRe = /(?:src|tests)\/[A-Za-z0-9_./-]+\.(?:c|h|js)\b/g;
    const dirObjsRe = /_dir_objs\s+([A-Za-z0-9_./-]+)/g;
    const srcDirRe = /\$SRC_DIR\/([A-Za-z0-9_./-]+\.c)\b/g;

    for (const target of ctest.allTargets) {
        const recipe = ctest.recipes.get(target) || "";
        const targetMods = new Set();
        const refFiles = new Set();

        let m;
        while ((m = cPathRe.exec(recipe)) !== null) refFiles.add(normPath(m[0]));
        while ((m = srcDirRe.exec(recipe)) !== null) refFiles.add(normPath("src/" + m[1]));
        while ((m = dirObjsRe.exec(recipe)) !== null) {
            const pref = normPath("src/" + m[1]) + "/";
            for (const sf of allSrcFiles) if (sf.startsWith(pref)) refFiles.add(sf);
        }

        const ctestFilesToScan = [];
        for (const rf of refFiles) {
            addToMapSet(fileToCtests, rf, target);
            if (rf.startsWith("tests/")) {
                const segs = rf.split("/");
                const td = segs.length >= 2 ? segs[0] + "/" + segs[1] : "";
                const dm = testDirToMod.get(td);
                if (dm) targetMods.add(dm);
                if (rf.endsWith(".c") || rf.endsWith(".js")) ctestFilesToScan.push(rf);
            } else if (rf.startsWith("src/")) {
                const ms = fileToModules.get(rf) || headerOwnerCache.get(rf);
                if (ms) for (const mn of ms) targetMods.add(mn);
            }
        }

        for (const tf of ctestFilesToScan) {
            const txt = rt.readText(tf);
            if (!txt) continue;
            for (const inc of parseIncludes(txt)) {
                const resolved = resolveInclude(tf, inc, srcFileSet);
                if (!resolved) continue;
                const ms = fileToModules.get(resolved) || headerOwnerCache.get(resolved);
                if (ms) for (const mn of ms) targetMods.add(mn);
            }
            let dm;
            while ((dm = dynaRe.exec(txt)) !== null) {
                const mn = exportToMod.get(dm[1]);
                if (mn) targetMods.add(mn);
            }
        }

        const nameParts = target.replace(/^test-/, "").split("-");
        if (nameParts.length >= 1) {
            const p0 = nameParts[0];
            const mn = exportToMod.get(p0) || (mods.has(p0) ? p0 : null);
            if (mn) targetMods.add(mn);
        }

        for (const mn of targetMods) {
            if (isProbeTarget(target)) modToProbes.get(mn).add(target);
            else modToCtests.get(mn).add(target);
            if (ctest.sanSet.has(target)) modToSan.get(mn).add(target);
        }
    }

    return {
        mods,
        exportToMod,
        testDirToMod,
        allSrcFiles,
        srcFileSet,
        fileToModules,
        headerOwnerCache,
        modToFiles,
        modToDirectSrc,
        modToKits,
        kitFileToModules,
        includes,
        revIncludes,
        revIncludeClosure,
        directDeps,
        reverseDeps,
        transitiveReverseDeps,
        jsSuites,
        bbSuites,
        modToJsSuites,
        modToBlackbox,
        fileToCoversSuites,
        ctest,
        modToCtests,
        modToSan,
        modToProbes,
        fileToCtests,
    };
}

const DOCS_ONLY_RE = /^(?:README\.md|API\.md|CLAUDE\.md|AGENT\.md|LICENSE.*|tools\/ISSUES\.md|docs\/.*|\.gitignore|\.editorconfig)$/;
const FULL_GATE_INFRA_RE = /^(?:build\.sh|install\.sh|Makefile.*|\.github\/.*|docker\/.*|tests\/lib\/.*|tests\/ctest\/run\.sh|tests\/ctest\/sweep-shards\.sh|tests\/suites\.sh|tests\/known-unrun\.txt|tests\/test-data\.tsv|tests\/asan_suppressions\.txt|tests\/tsan_suppressions\.txt|tests\/blackbox\/run\.sh|tests\/gen_ca_bundle\.sh|tools\/modules\.tsv|tools\/dts-order\.tsv|tools\/run-suite\.sh|tools\/run-tests-parallel\.sh|tools\/test-slot\.sh|tools\/bounded-run\.sh|tools\/asan-js-smoke\.js|tools\/static-checks\.js|tools\/ci-affected\.js)$/;
const URING_RELEVANT_MODS = new Set([
    "uring", "net", "file", "async", "http", "tls", "webrtc", "dns", "proxy",
    "postgres", "mysql", "redis", "smtp", "imap", "pop3", "ftp", "grpc",
    "mqtt", "nats", "s3", "ssh", "sftp", "wireguard", "mesh", "smpp",
    "pty", "sys", "llm", "scrape", "netip", "sqlite", "jobqueue", "docdb", "mmapds", "kv",
]);
const CORE_TEST_DIRS = new Set([
    "tests/core", "tests/cli", "tests/esworst", "tests/importmap", "tests/memory",
    "tests/probes", "tests/stream", "tests/wpt", "tests/ds-standalone", "tests/structures",
    "tests/fv", "tests/api",
]);

function planForChanges(graph, changedFiles, opts) {
    const files = [...new Set(changedFiles.map(normPath).filter(Boolean))].sort();
    const forceFull = !!(opts && opts.full);

    const makeFull = (reason) => ({
        mode: "full",
        reason,
        changed_files: files,
        direct_modules: [],
        affected_modules: [...graph.mods.keys()].sort(),
        run_build: true,
        run_gcc: true,
        run_musl: true,
        run_uring: true,
        js_suites: graph.jsSuites,
        ctest_targets: graph.ctest.regularTargets,
        san_targets: graph.ctest.sanTargets,
        probe_targets: graph.ctest.probeTargets,
        blackbox_suites: graph.bbSuites,
        asan_smoke_modules: [],
        has_js: graph.jsSuites.length > 0,
        has_ctest: graph.ctest.regularTargets.length > 0,
        has_san: graph.ctest.sanTargets.length > 0,
        has_probes: graph.ctest.probeTargets.length > 0,
        has_blackbox: graph.bbSuites.length > 0,
        has_asan_smoke: true,
    });

    if (forceFull) return makeFull("full gate requested (--full / main branch / label)");
    if (files.length === 0) return makeFull("no changed files detected; defaulting to full gate");

    if (files.every((f) => DOCS_ONLY_RE.test(f))) {
        return {
            mode: "docs_only",
            reason: "only documentation/metadata files changed",
            changed_files: files,
            direct_modules: [],
            affected_modules: [],
            run_build: false,
            run_gcc: false,
            run_musl: false,
            run_uring: false,
            js_suites: [],
            ctest_targets: [],
            san_targets: [],
            probe_targets: [],
            blackbox_suites: [],
            asan_smoke_modules: [],
            has_js: false,
            has_ctest: false,
            has_san: false,
            has_probes: false,
            has_blackbox: false,
            has_asan_smoke: false,
        };
    }

    const directMods = new Set();
    const extraJs = new Set();
    const extraBlackbox = new Set();
    const extraCtests = new Set();
    const extraSan = new Set();
    const extraProbes = new Set();
    let touchedC = false;
    let touchedModuleDts = false;
    let touchedBundledDts = false;

    for (const f of files) {
        if (DOCS_ONLY_RE.test(f) || f === "tools/module-deps.csv") continue;
        if (FULL_GATE_INFRA_RE.test(f)) {
            return makeFull("build/CI/harness file changed: " + f);
        }
        if (f === "dynajs.d.ts") {
            touchedBundledDts = true;
            continue;
        }
        if (f === "src/pool.d.ts" || f === "src/pool.js") {
            return makeFull("shared engine pool surface changed: " + f);
        }
        if (f.startsWith("src/fuzz/") || f.startsWith("src/compat/")) {
            continue;
        }
        if (f.startsWith("src/")) {
            if (f === "src/dyna-aio-uring.c" || f === "src/dyna-uring.c") {
                return makeFull("sensitive io_uring core changed: " + f);
            }
            if (/\.(c|h|inc)$/.test(f)) touchedC = true;
            if (f.endsWith(".d.ts")) touchedModuleDts = true;

            const directOwners = graph.fileToModules.get(f);
            if (directOwners && directOwners.size > 0) {
                for (const mn of directOwners) directMods.add(mn);
                if (f.endsWith(".h")) {
                    const clos = graph.revIncludeClosure(f);
                    for (const cf of clos) {
                        if (cf === f) continue;
                        const cm = graph.fileToModules.get(cf);
                        if (cm && cm.size) for (const mn of cm) directMods.add(mn);
                        else if (cf.endsWith(".c")) return makeFull("header " + f + " is included by engine core file " + cf);
                    }
                }
                continue;
            }
            const hdrOwners = graph.headerOwnerCache.get(f);
            if (hdrOwners && hdrOwners.size > 0) {
                for (const mn of hdrOwners) directMods.add(mn);
                continue;
            }
            const modMatch = /^src\/modules\/([^/]+)\//.exec(f);
            if (modMatch) {
                const dirName = modMatch[1];
                const mn = graph.mods.has(dirName) ? dirName : graph.exportToMod.get(dirName);
                if (mn) {
                    directMods.add(mn);
                    continue;
                }
            }
            let specHit = false;
            for (const m of graph.mods.values()) {
                if (matchesSpecEntries(m.src, f) || matchesSpecEntries(m.kits, f)) {
                    directMods.add(m.name);
                    specHit = true;
                }
            }
            if (specHit) continue;
            return makeFull("engine core or unmapped src file changed: " + f);
        }

        if (f.startsWith("tests/")) {
            for (const s of graph.fileToCoversSuites.get(f) || []) extraJs.add(s);
            for (const ct of graph.fileToCtests.get(f) || []) {
                if (isProbeTarget(ct)) extraProbes.add(ct);
                else extraCtests.add(ct);
                if (graph.ctest.sanSet.has(ct)) extraSan.add(ct);
            }
            const segs = f.split("/");
            const td = segs.length >= 2 ? segs[0] + "/" + segs[1] : "";
            const dm = graph.testDirToMod.get(td);
            if (dm) {
                directMods.add(dm);
                if (f.endsWith(".js") && graph.jsSuites.includes(f)) extraJs.add(f);
                continue;
            }
            if (f.startsWith("tests/blackbox/bb_") && f.endsWith(".js")) {
                extraJs.add(f);
                extraBlackbox.add(f);
                const stem = f.slice("tests/blackbox/bb_".length, -3);
                const mn = graph.exportToMod.get(stem) || (graph.mods.has(stem) ? stem : null);
                if (mn) directMods.add(mn);
                continue;
            }
            if (f.endsWith(".js") && graph.jsSuites.includes(f)) {
                extraJs.add(f);
                if (CORE_TEST_DIRS.has(td)) continue;
                continue;
            }
            if (f.endsWith(".c") || f.endsWith(".h")) {
                if (extraCtests.size > 0 || extraProbes.size > 0 || extraSan.size > 0) continue;
                return makeFull("unmapped C test file changed: " + f);
            }
            continue;
        }

        if (f.startsWith("tools/")) {
            for (const s of graph.fileToCoversSuites.get(f) || []) extraJs.add(s);
            if (extraJs.size === 0) return makeFull("shared tool changed: " + f);
            continue;
        }

        return makeFull("top-level or unmapped file changed: " + f);
    }

    if (touchedBundledDts && !touchedModuleDts) {
        return makeFull("bundled dynajs.d.ts changed without a scoped module .d.ts");
    }

    const affectedMods = graph.transitiveReverseDeps(directMods);
    if (affectedMods.size >= 40) {
        return makeFull("blast radius too wide (" + affectedMods.size + " affected modules); running full gate");
    }

    const jsSet = new Set(extraJs);
    const bbSet = new Set(extraBlackbox);
    const ctSet = new Set(extraCtests);
    const sanSet = new Set(extraSan);
    const probeSet = new Set(extraProbes);
    const asanDirs = new Set();

    for (const mn of affectedMods) {
        for (const s of graph.modToJsSuites.get(mn) || []) jsSet.add(s);
        for (const b of graph.modToBlackbox.get(mn) || []) bbSet.add(b);
        for (const c of graph.modToCtests.get(mn) || []) ctSet.add(c);
        for (const sa of graph.modToSan.get(mn) || []) sanSet.add(sa);
        for (const p of graph.modToProbes.get(mn) || []) probeSet.add(p);
        const modRow = graph.mods.get(mn);
        if (modRow) {
            for (const td of modRow.tests) {
                const sub = td.replace(/^tests\//, "").replace(/\/+$/, "");
                if (sub && !["lib", "ctest", "ref", "corpus", "interop", "blackbox", "agent", "sdl", "ui", "raylib", "uring"].includes(sub)) {
                    asanDirs.add(sub);
                }
            }
        }
    }
    for (const f of files) {
        for (const s of graph.fileToCoversSuites.get(f) || []) jsSet.add(s);
    }

    const jsList = [...jsSet].sort();
    const bbList = [...bbSet].sort();
    const ctList = [...ctSet].sort();
    const sanList = [...sanSet].sort();
    const probeList = [...probeSet].sort();
    const asanList = [...asanDirs].sort();
    const runUring = touchedC && [...affectedMods].some((m) => URING_RELEVANT_MODS.has(m));

    return {
        mode: "scoped",
        reason: "scoped to " + affectedMods.size + " affected module(s): " + ([...affectedMods].sort().join(", ") || "(direct suites)"),
        changed_files: files,
        direct_modules: [...directMods].sort(),
        affected_modules: [...affectedMods].sort(),
        run_build: true,
        run_gcc: touchedC,
        run_musl: touchedC,
        run_uring: runUring,
        js_suites: jsList,
        ctest_targets: ctList,
        san_targets: sanList,
        probe_targets: probeList,
        blackbox_suites: bbList,
        asan_smoke_modules: asanList,
        has_js: jsList.length > 0,
        has_ctest: ctList.length > 0,
        has_san: sanList.length > 0,
        has_probes: probeList.length > 0,
        has_blackbox: bbList.length > 0,
        has_asan_smoke: asanList.length > 0,
    };
}

function csvEscape(v) {
    const s = String(v == null ? "" : v);
    if (/[",\n\r]/.test(s)) return '"' + s.replace(/"/g, '""') + '"';
    return s;
}

function generateCsv(graph) {
    const header = [
        "module", "kind", "exports", "direct_deps", "reverse_deps",
        "shared_kits", "tests_dir", "js_suites", "ctests", "san_targets", "probes", "blackbox_suites",
    ];
    const rows = [header.join(",")];
    const modNames = [...graph.mods.keys()].sort();
    for (const mn of modNames) {
        const m = graph.mods.get(mn);
        const ddeps = [...(graph.directDeps.get(mn) || [])].sort();
        const rdeps = [...graph.transitiveReverseDeps([mn])].filter((x) => x !== mn).sort();
        const sharedKits = new Set();
        for (const kf of graph.modToKits.get(mn) || []) {
            const sharers = graph.kitFileToModules.get(kf);
            if (sharers && sharers.size > 1) {
                const segs = kf.split("/");
                sharedKits.add(segs.length >= 3 && segs[1] === "core" ? segs[0] + "/" + segs[1] + "/" + segs[2] : kf);
            }
        }
        const bbs = [...(graph.modToBlackbox.get(mn) || [])].map((p) => p.slice(p.lastIndexOf("/") + 1)).sort();
        rows.push([
            mn,
            m.kind,
            m.exports.join(" "),
            ddeps.join(" "),
            rdeps.join(" "),
            [...sharedKits].sort().join(" "),
            m.tests.join(" "),
            (graph.modToJsSuites.get(mn) || new Set()).size,
            (graph.modToCtests.get(mn) || new Set()).size,
            (graph.modToSan.get(mn) || new Set()).size,
            (graph.modToProbes.get(mn) || new Set()).size,
            bbs.join(" "),
        ].map(csvEscape).join(","));
    }
    return rows.join("\n") + "\n";
}

function writeGithubOutputs(rt, outPath, plan) {
    const lines = [
        "mode=" + plan.mode,
        "reason=" + plan.reason.replace(/\r?\n/g, " "),
        "direct_modules=" + plan.direct_modules.join(","),
        "affected_modules=" + plan.affected_modules.join(","),
        "run_build=" + String(plan.run_build),
        "run_gcc=" + String(plan.run_gcc),
        "run_musl=" + String(plan.run_musl),
        "run_uring=" + String(plan.run_uring),
        "has_js=" + String(plan.has_js),
        "has_ctest=" + String(plan.has_ctest),
        "has_san=" + String(plan.has_san),
        "has_probes=" + String(plan.has_probes),
        "has_blackbox=" + String(plan.has_blackbox),
        "has_asan_smoke=" + String(plan.has_asan_smoke),
        "js_count=" + plan.js_suites.length,
        "ctest_count=" + plan.ctest_targets.length,
        "san_count=" + plan.san_targets.length,
        "probe_count=" + plan.probe_targets.length,
        "blackbox_count=" + plan.blackbox_suites.length,
        "asan_smoke_modules=" + plan.asan_smoke_modules.join(","),
    ];
    rt.appendText(outPath, lines.join("\n") + "\n");
}

function formatSummary(plan) {
    const rows = [
        "### Dynamic CI Scope (`tools/ci-affected.js`)",
        "",
        "- **Mode**: `" + plan.mode + "` — " + plan.reason,
        "- **Changed files**: " + plan.changed_files.length,
        "- **Direct modules**: " + (plan.direct_modules.length ? plan.direct_modules.map((m) => "`" + m + "`").join(", ") : "_none_"),
        "- **Affected modules (with reverse deps)**: " + (plan.mode === "full" ? "_all (" + plan.affected_modules.length + ")_" : (plan.affected_modules.length ? plan.affected_modules.map((m) => "`" + m + "`").join(", ") : "_none_")),
        "- **Lanes**: `build=" + plan.run_build + "`, `gcc=" + plan.run_gcc + "`, `musl=" + plan.run_musl + "`, `io_uring=" + plan.run_uring + "`",
        "- **Selected test counts**: JS=`" + plan.js_suites.length + "`, CTests=`" + plan.ctest_targets.length + "`, ASan=`" + plan.san_targets.length + "`, Probes=`" + plan.probe_targets.length + "`, Black-Box=`" + plan.blackbox_suites.length + "`",
        "",
    ];
    return rows.join("\n");
}

function runSelftest(rt, graph) {
    const cases = [
        {
            name: "isolated module (jobqueue)",
            files: ["src/modules/jobqueue/jobqueue-module.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("jobqueue") &&
                p.affected_modules.length <= 3 &&
                p.js_suites.some((s) => s.startsWith("tests/jobqueue/")) &&
                p.ctest_targets.includes("test-jobqk") &&
                p.probe_targets.includes("test-jobqueue-isweep") &&
                p.run_gcc === true && p.run_musl === true,
        },
        {
            name: "isolated non-io module (csv skips uring)",
            files: ["src/modules/csv/csv-module.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("csv") &&
                p.run_gcc === true && p.run_musl === true && p.run_uring === false,
        },
        {
            name: "shared kit (cronk -> cron + jobqueue)",
            files: ["src/core/cronk/cronk-next.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("cron") &&
                p.affected_modules.includes("jobqueue") &&
                p.js_suites.some((s) => s.startsWith("tests/cron/")) &&
                p.js_suites.some((s) => s.startsWith("tests/jobqueue/")),
        },
        {
            name: "upstream dep (http -> http + llm + s3 + scrape)",
            files: ["src/modules/http/http-module.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("http") &&
                p.affected_modules.includes("llm") &&
                p.affected_modules.includes("s3") &&
                p.affected_modules.includes("scrape") &&
                p.run_uring === true,
        },
        {
            name: "feature dep (tls -> net/http/postgres/redis/webrtc/smtp/etc)",
            files: ["src/dyna-tls.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("tls") &&
                p.affected_modules.includes("http") &&
                p.affected_modules.includes("postgres") &&
                p.affected_modules.includes("redis") &&
                p.affected_modules.includes("net") &&
                p.affected_modules.includes("webrtc") &&
                p.run_uring === true,
        },
        {
            name: "deleted file inside module kit dir stays scoped",
            files: ["src/core/jobqk/removed-helper.c"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("jobqueue") &&
                p.affected_modules.length === 1,
        },
        {
            name: "shared header (dyn-cronk.h -> cron + jobqueue)",
            files: ["src/core/dyn-cronk.h"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("cron") &&
                p.affected_modules.includes("jobqueue"),
        },
        {
            name: "module d.ts + regenerated dynajs.d.ts stays scoped",
            files: ["src/modules/jobqueue/jobqueue.d.ts", "dynajs.d.ts"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("jobqueue") &&
                p.run_gcc === false && p.run_musl === false && p.run_uring === false,
        },
        {
            name: "standalone dynajs.d.ts promotes to full",
            files: ["dynajs.d.ts"],
            check: (p) => p.mode === "full",
        },
        {
            name: "engine core edit promotes to full",
            files: ["src/vm/interpreter.inc.c"],
            check: (p) => p.mode === "full" && p.run_uring === true,
        },
        {
            name: "io_uring core edit promotes to full",
            files: ["src/dyna-aio-uring.c"],
            check: (p) => p.mode === "full" && p.run_uring === true,
        },
        {
            name: "CI workflow edit promotes to full",
            files: [".github/workflows/ci.yml"],
            check: (p) => p.mode === "full",
        },
        {
            name: "docs-only edit skips builds",
            files: ["README.md"],
            check: (p) => p.mode === "docs_only" && p.run_build === false && p.run_gcc === false && p.js_suites.length === 0,
        },
        {
            name: "JS test-only edit stays scoped and skips gcc/musl/uring",
            files: ["tests/csv/test_csv_parse.js"],
            check: (p) => p.mode === "scoped" &&
                p.affected_modules.includes("csv") &&
                p.run_gcc === false && p.run_musl === false && p.run_uring === false,
        },
    ];
    let failed = 0;
    for (const tc of cases) {
        const plan = planForChanges(graph, tc.files, {});
        if (tc.check(plan)) {
            rt.print("  ok   " + tc.name + " -> mode=" + plan.mode + " mods=[" + plan.affected_modules.slice(0, 6).join(",") + (plan.affected_modules.length > 6 ? ",..." : "") + "] js=" + plan.js_suites.length + " ct=" + plan.ctest_targets.length);
        } else {
            rt.err("  FAIL " + tc.name + " -> " + JSON.stringify({ mode: plan.mode, reason: plan.reason, mods: plan.affected_modules, js: plan.js_suites.length, ct: plan.ctest_targets.length, probes: plan.probe_targets.length, gcc: plan.run_gcc, uring: plan.run_uring }));
            failed++;
        }
    }
    if (failed > 0) {
        rt.err("ci-affected selftest: " + failed + " failed");
        rt.exit(1);
    }
    rt.print("ci-affected selftest: " + cases.length + "/" + cases.length + " passed");
}

async function main() {
    const rt = await makeRuntime();
    const args = rt.argv;
    const opts = {
        base: "",
        head: "HEAD",
        files: null,
        full: false,
        json: false,
        writeCsv: null,
        checkCsv: null,
        githubOutput: "",
        summary: "",
        planDir: "",
        selftest: false,
        help: false,
    };
    const pos = [];
    for (let i = 0; i < args.length; i++) {
        const a = args[i];
        if (a === "--base") opts.base = args[++i] || "";
        else if (a === "--head") opts.head = args[++i] || "HEAD";
        else if (a === "--files") opts.files = (args[++i] || "").split(",").filter(Boolean);
        else if (a === "--full") opts.full = true;
        else if (a === "--json") opts.json = true;
        else if (a === "--github-output") opts.githubOutput = args[++i] || "";
        else if (a === "--summary") opts.summary = args[++i] || "";
        else if (a === "--plan-dir") opts.planDir = args[++i] || "";
        else if (a === "--write-csv") opts.writeCsv = (args[i + 1] && !args[i + 1].startsWith("-")) ? args[++i] : "tools/module-deps.csv";
        else if (a === "--check-csv") opts.checkCsv = (args[i + 1] && !args[i + 1].startsWith("-")) ? args[++i] : "tools/module-deps.csv";
        else if (a === "--selftest") opts.selftest = true;
        else if (a === "--help" || a === "-h") opts.help = true;
        else pos.push(a);
    }
    if (opts.help) {
        rt.print("Usage: ./dynajs tools/ci-affected.js [--base REF] [--head REF] [--files A,B] [--full] [--json] [--plan-dir DIR] [--github-output PATH] [--summary PATH]");
        rt.print("       ./dynajs tools/ci-affected.js --write-csv [PATH] | --check-csv [PATH] | --selftest");
        rt.exit(0);
    }

    const graph = buildGraph(rt);

    if (opts.selftest) {
        runSelftest(rt, graph);
        rt.exit(0);
    }
    if (opts.writeCsv) {
        const csv = generateCsv(graph);
        rt.writeText(opts.writeCsv, csv);
        rt.print("ci-affected: wrote " + opts.writeCsv + " (" + graph.mods.size + " modules)");
        rt.exit(0);
    }
    if (opts.checkCsv) {
        const want = generateCsv(graph);
        const got = rt.readText(opts.checkCsv);
        if (got === null) {
            rt.err("ci-affected: missing " + opts.checkCsv + " (run ./dynajs tools/ci-affected.js --write-csv)");
            rt.exit(1);
        }
        if (got !== want) {
            rt.err("ci-affected: " + opts.checkCsv + " is out of date; regenerate with ./dynajs tools/ci-affected.js --write-csv");
            rt.exit(1);
        }
        rt.print("ci-affected: " + opts.checkCsv + " up to date (" + graph.mods.size + " modules)");
        rt.exit(0);
    }

    let changed = opts.files || (pos.length ? pos : null);
    if (!changed) {
        if (opts.full) {
            changed = [];
        } else if (!opts.base) {
            rt.err("ci-affected: pass --base REF, --files A,B, --full, --write-csv, --check-csv, or --selftest");
            rt.exit(2);
        }
    }
    if (!changed) {
        const r = rt.exec("git", ["diff", "--name-only", opts.base + "..." + opts.head]);
        if (r.code !== 0) {
            const r2 = rt.exec("git", ["diff", "--name-only", opts.base, opts.head]);
            if (r2.code !== 0) {
                rt.err("ci-affected: git diff failed: " + (r.err || r2.err));
                rt.exit(2);
            }
            changed = r2.out.split("\n").map((s) => s.trim()).filter(Boolean);
        } else {
            changed = r.out.split("\n").map((s) => s.trim()).filter(Boolean);
        }
    }

    const plan = planForChanges(graph, changed, { full: opts.full });

    if (opts.planDir) {
        const d = opts.planDir.replace(/\/+$/, "");
        rt.mkdirP(d);
        rt.writeText(d + "/plan.json", JSON.stringify(plan, null, 2) + "\n");
        rt.writeText(d + "/js_suites.txt", plan.js_suites.length ? plan.js_suites.join("\n") + "\n" : "");
        rt.writeText(d + "/ctest_targets.txt", plan.ctest_targets.length ? plan.ctest_targets.join("\n") + "\n" : "");
        rt.writeText(d + "/san_targets.txt", plan.san_targets.length ? plan.san_targets.join("\n") + "\n" : "");
        rt.writeText(d + "/probe_targets.txt", plan.probe_targets.length ? plan.probe_targets.join("\n") + "\n" : "");
        rt.writeText(d + "/blackbox_suites.txt", plan.blackbox_suites.length ? plan.blackbox_suites.join("\n") + "\n" : "");
    }
    if (opts.githubOutput) writeGithubOutputs(rt, opts.githubOutput, plan);
    if (opts.summary) rt.appendText(opts.summary, formatSummary(plan));

    if (opts.json) rt.print(JSON.stringify(plan, null, 2));
    else rt.print(formatSummary(plan));
}

main().catch((e) => {
    const msg = e && e.stack ? e.stack : String(e);
    if (typeof globalThis.print === "function") globalThis.print("ci-affected error: " + msg);
    else console.error("ci-affected error:", msg);
    if (IS_DYNA) import("dyna:sys").then((s) => s.exit(1));
    else process.exit(1);
});
