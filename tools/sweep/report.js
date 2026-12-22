// library: imported by tools/sweep.js
// Status reporting, JSON summary, newest-file sorting, and sample extraction.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import { wb, iw, ch, trim, u16head } from "./lib.js";
import { slurpSafe } from "./joins.js";

function fileText(p) {
    if (!file.exists(p)) return { ok: false, text: "" };
    return slurpSafe(p);
}

function mtimeSec(p) {
    try {
        return Math.floor(file.stat(p).mtimeMs / 1000);
    } catch {
        return 0;
    }
}

function mtimeMs(p) {
    try {
        return file.stat(p).mtimeMs;
    } catch {
        return 0;
    }
}

export function daysOf(d) {
    return Math.floor(Date.parse(`${d}T00:00:00Z`) / 86400000);
}

function findDate(s) {
    const re = /20[0-9]{2}-[0-9]{2}-[0-9]{2}/g;
    let m;
    while ((m = re.exec(s)) !== null) {
        if (wb(s, m.index) && !iw(ch(s, m.index + 10))) return m[0];
    }
    return "";
}

export function issuesAfterQueue(text, horizon) {
    const lines = text.split("\n");
    let q = -1;
    for (let i = 0; i < lines.length; i++) {
        if (/^## QUEUE($|[^A-Za-z0-9_])/.test(lines[i])) { q = i; break; }
    }
    if (q === -1) return [];
    let end = -1;
    for (let i = q + 1; i < lines.length; i++) {
        if (/^## /.test(lines[i])) { end = i; break; }
    }
    if (end === -1) return [];
    let max = 0;
    for (let i = 0; i < lines.length; i++) {
        let rest = lines[i];
        while (true) {
            const d = findDate(rest);
            if (!d) break;
            const days = daysOf(d);
            if (days > max) max = days;
            rest = rest.slice(rest.indexOf(d) + 10);
        }
    }
    const out = [];
    for (let i = end; i < lines.length; i++) {
        if (!/^(#{2,3} |[A-Z][A-Z0-9 -]{2,}:)/.test(lines[i])) continue;
        const d = findDate(lines[i]);
        if (d && daysOf(d) >= max - horizon) {
            out.push({ line: i + 1, text: u16head(lines[i], 110) });
        }
    }
    return out;
}

function countRows(p) {
    const r = fileText(p);
    if (!r.ok) return "missing";
    const lines = r.text.split("\n");
    let c = 0;
    for (let i = 0; i < lines.length; i++) if (lines[i] && !lines[i].startsWith("#")) c++;
    return String(c);
}

function listDirSafe(d) {
    try {
        return file.readDir(d);
    } catch {
        return [];
    }
}

async function readStreamText(stream) {
    const reader = stream.getReader();
    const chunks = [];
    let total = 0;
    try {
        while (true) {
            const { value, done } = await reader.read();
            if (done) break;
            if (value && value.length) {
                chunks.push(value);
                total += value.length;
            }
        }
    } catch {
        return "";
    } finally {
        try { reader.releaseLock(); } catch {}
    }
    if (!total) return "";
    if (chunks.length === 1) return new TextDecoder().decode(chunks[0]);
    const buf = new Uint8Array(total);
    let off = 0;
    for (let i = 0; i < chunks.length; i++) {
        buf.set(chunks[i], off);
        off += chunks[i].length;
    }
    return new TextDecoder().decode(buf);
}

async function spawnLines(cmd, args) {
    let proc;
    try {
        proc = new sys.Spawn(cmd, args, { stdin: "ignore", stdout: "pipe", stderr: "ignore", timeoutMs: 5000 });
    } catch {
        return { ok: false, lines: [] };
    }
    const [text, res] = await Promise.all([readStreamText(proc.stdout), proc.wait()]);
    proc.close();
    if (res.code !== 0 || res.timedOut) return { ok: false, lines: [] };
    const lines = text ? text.replace(/\n$/, "").split("\n") : [];
    return { ok: true, lines };
}

function patchesScan(aw, d, depth, mm, out) {
    const entries = listDirSafe(d);
    for (let i = 0; i < entries.length; i++) {
        const e = entries[i];
        const p = `${d}/${e.name}`;
        if (e.isDir && depth < 2 && !/^(\.git|\.obj|src|tests|tools|logs|bench|examples|asan-out|corpus|node_modules)/.test(e.name)) {
            patchesScan(aw, p, depth + 1, mm, out);
        } else if (e.isFile && e.name.endsWith(".patch") && mtimeSec(p) > mm) {
            out.push(p.slice(aw.length + 1));
        }
    }
}

const RE_CONFLICT_LINE = /^(<<<<<<< |=======$|>>>>>>> )/m;

export async function statusReport(root, aw) {
    // Launch external commands up front with --threads=1 -F on git grep (8x less CPU than -E), then verify matches.
    const gitStatusP = spawnLines("git", ["-C", root, "status", "--porcelain"]);
    const awEntries = listDirSafe(aw);
    const workDirs = [];
    for (let k = 0; k < awEntries.length; k++) {
        const e = awEntries[k];
        if (!e.isDir || !e.name.startsWith("work")) continue;
        const d = `${aw}/${e.name}`;
        if (!file.exists(`${d}/.git`)) continue;
        workDirs.push({
            name: e.name,
            dir: d,
            grepP: spawnLines("git", ["-C", d, "grep", "--threads=1", "-l", "-F", "-e", "<<<<<<< ", "-e", "=======", "-e", ">>>>>>> ", "--", "."]),
            diffP: spawnLines("git", ["-C", d, "diff", "--name-only", "--diff-filter=U"]),
        });
    }
    const launchctlP = sys.platform() === "darwin" ? spawnLines("launchctl", ["list"]) : null;
    const pgrepP = spawnLines("pgrep", ["-fl", "redis-server|postgres|sshd -D|/sshd |sleep [0-9]"]);

    const st = [];
    let t = fileText(`${root}/tools/ISSUES.md`).text || fileText(`${aw}/ISSUES.md`).text;
    if (t) {
        const q = t.indexOf("## QUEUE");
        let sec = "";
        if (q !== -1) {
            const e = t.indexOf("\n## ", q + 4);
            sec = e !== -1 ? t.slice(q, e) : t.slice(q);
        }
        const heads = [];
        const lines = sec.split("\n");
        for (let i = 0; i < lines.length && heads.length < 15; i++) {
            if (lines[i].startsWith("### ")) heads.push(lines[i]);
        }
        st.push(`QUEUE (first ${heads.length} headings, tools/ISSUES.md):`);
        for (let i = 0; i < heads.length; i++) st.push(`  ${u16head(heads[i].slice(4), 146)}`);
        const ap = issuesAfterQueue(t, 2);
        const summary = ap.slice(0, 3).map((x) => `L${x.line} ${u16head(x.text, 50)}`).join("; ");
        st.push(`ISSUES appended after QUEUE (recent; belong inside it): ${ap.length ? `${ap.length} (${summary})` : "none"}`);
    } else {
        st.push(`QUEUE: tools/ISSUES.md not found under ${root}`);
    }

    t = fileText(`${aw}/merges.tsv`).text;
    if (t) {
        const rows = trim(t).split("\n").filter((l) => l && !l.startsWith("date\t"));
        st.push("last merges:");
        for (let i = Math.max(0, rows.length - 5); i < rows.length; i++) st.push(`  ${u16head(rows[i], 150)}`);
    }

    t = fileText(`${aw}/bugs.tsv`).text;
    if (t) {
        const lines = trim(t).split("\n");
        const cnt = new Map();
        const order = [];
        for (let i = 1; i < lines.length; i++) {
            const cols = lines[i].split("\t");
            const k = trim(cols[1] || "?");
            if (!cnt.has(k)) { cnt.set(k, 0); order.push(k); }
            cnt.set(k, cnt.get(k) + 1);
        }
        order.sort((a, b) => cnt.get(b) - cnt.get(a));
        st.push("bugs.tsv by found-by: " + order.map((k) => `${k} ${cnt.get(k)}`).join(", "));
    }

    const RE_LEDGER = /^([^\t\n]+)\t([^\t\n]*)/gm;
    const ledgerPaths = [`${aw}/manual-run/ledger.tsv`, `${root}/logs/run2/ledger.tsv`];
    for (let k = 0; k < ledgerPaths.length; k++) {
        const lp = ledgerPaths[k];
        if (!file.exists(lp)) continue;
        let fd = -1;
        try { fd = posix.open(lp, posix.O_RDONLY); } catch { continue; }
        const last = new Map();
        const lo = [];
        const buf = new Uint8Array(262144);
        const dec = new TextDecoder();
        let carry = "";
        let anyBytes = false;
        try {
            while (true) {
                const n = posix.read(fd, buf);
                if (!n || n <= 0) break;
                anyBytes = true;
                const s = carry + dec.decode(n === buf.length ? buf : buf.subarray(0, n));
                const lastNl = s.lastIndexOf("\n");
                const part = lastNl === -1 ? "" : s.slice(0, lastNl + 1);
                carry = lastNl === -1 ? s : s.slice(lastNl + 1);
                if (part) {
                    RE_LEDGER.lastIndex = 0;
                    let m;
                    while ((m = RE_LEDGER.exec(part)) !== null) {
                        const suite = m[1];
                        if (suite !== "suite") {
                            if (!last.has(suite)) lo.push(suite);
                            last.set(suite, m[2]);
                        }
                    }
                }
            }
            if (carry) {
                RE_LEDGER.lastIndex = 0;
                const m = RE_LEDGER.exec(carry);
                if (m && m[1] !== "suite") {
                    if (!last.has(m[1])) lo.push(m[1]);
                    last.set(m[1], m[2]);
                }
            }
        } finally {
            posix.close(fd);
        }
        if (!anyBytes) continue;
        const failed = [];
        for (let i = 0; i < lo.length; i++) {
            if (last.get(lo[i]) !== "0") failed.push(`${lo[i]} rc=${last.get(lo[i])}`);
        }
        const rel = ledgerPaths[k].startsWith(root + "/") ? ledgerPaths[k].slice(root.length + 1) : ledgerPaths[k];
        const fstr = failed.length
            ? failed.slice(0, 10).join(", ") + (failed.length > 10 ? ` +${failed.length - 10}` : "")
            : "none";
        st.push(`ledger ${rel}: ${lo.length} suites, last row failed: ${fstr}`);
    }

    const mm = mtimeSec(`${aw}/merges.tsv`);
    const pats = [];
    if (mm) patchesScan(aw, aw, 0, mm, pats);
    const pstr = pats.length
        ? pats.slice(0, 8).join(" ") + (pats.length > 8 ? ` +${pats.length - 8}` : "")
        : "none";
    st.push(`patches newer than last merge: ${pstr}`);

    const rGit = await gitStatusP;
    if (rGit.ok) {
        const cnt = new Map();
        const order = [];
        for (let i = 0; i < rGit.lines.length; i++) {
            if (!rGit.lines[i]) continue;
            const k = trim(rGit.lines[i].slice(0, 2)) || "?";
            if (!cnt.has(k)) { cnt.set(k, 0); order.push(k); }
            cnt.set(k, cnt.get(k) + 1);
        }
        st.push(`git status: ${order.length ? order.map((k) => `${k} ${cnt.get(k)}`).join(", ") : "clean"}`);
    }

    const hits = [];
    for (let k = 0; k < workDirs.length; k++) {
        const wd = workDirs[k];
        const [g1, g2] = await Promise.all([wd.grepP, wd.diffP]);
        const seen = new Set();
        const files = [];
        if (g1.ok) {
            for (const f of g1.lines) {
                if (!f || seen.has(f)) continue;
                const r = slurpSafe(`${wd.dir}/${f}`);
                if (r.ok && RE_CONFLICT_LINE.test(r.text)) {
                    seen.add(f);
                    files.push(f);
                }
            }
        }
        if (g2.ok) for (const f of g2.lines) if (f && !seen.has(f)) { seen.add(f); files.push(f); }
        if (files.length) {
            hits.push(`${wd.name}: ${files.slice(0, 4).join(" ")}${files.length > 4 ? ` +${files.length - 4}` : ""}`);
        }
    }
    st.push(`conflict markers in .agent-work/work*: ${hits.length ? hits.join("; ") : "none"}`);

    if (launchctlP) {
        const rLc = await launchctlP;
        if (rLc.ok) {
            const on = [];
            for (const l of rLc.lines) {
                if (l.indexOf("homebrew.mxcl.") !== -1 && /^[0-9]/.test(l)) {
                    on.push(l.replace(/.*homebrew\.mxcl\./, ""));
                }
            }
            st.push(`brew services running: ${on.length ? on.join(", ") : "none"}`);
        }
    }

    const rPg = await pgrepP;
    const procs = rPg.lines.filter((l) => l && l.indexOf("pgrep") === -1);
    st.push(`stray processes: ${procs.length ? `${procs.length} (${procs.slice(0, 4).map((l) => u16head(l, 60)).join("; ")})` : "none"}`);

    st.push(`defects baseline rows: tree ${countRows(`${root}/tools/defects-baseline.tsv`)}, ref ${countRows(`${aw}/defects-baseline.ref.tsv`)}`);

    const staticEntries = listDirSafe(`${aw}/static`);
    const nowSec = Math.floor(Date.now() / 1000);
    for (let k = 0; k < staticEntries.length; k++) {
        const e = staticEntries[k];
        if (!e.isFile || !e.name.endsWith(".log") || !/^(static-checks|defects-scan|dod_scan|no-comments|hardening)/.test(e.name)) continue;
        const p = `${aw}/static/${e.name}`;
        const lines = trim(fileText(p).text).split("\n");
        const ls = lines.length && lines[lines.length - 1] ? lines[lines.length - 1] : "(empty)";
        const hrs = Math.round((nowSec - mtimeSec(p)) / 3600);
        st.push(`  ${e.name.slice(0, -4)} (${hrs}h): ${u16head(ls, 110)}`);
    }
    return st;
}

export function sweepJson(outPath, ctx) {
    const {
        full, ms, phases, nfile, bytes, skippedBig,
        timing, findingsCount, newCount, baselineNote,
        rules, counts, prevCounts, metricsList, mfHave, mfSync, mfAsync,
        haveR18, r18Rows, statusLines,
    } = ctx;

    const anyObject = {};
    for (let i = 0; i < metricsList.length; i++) {
        anyObject[metricsList[i].name] = { any: metricsList[i].any, object: metricsList[i].obj };
    }
    const obj = {
        version: 1,
        at: new Date().toISOString().replace(/\.\d{3}Z$/, ".000Z"),
        full,
        ms: Math.floor(ms),
        phases: phases.map(([name, t]) => [name, Math.round(t)]),
        files: nfile,
        bytes,
        skippedBig,
        timing: timing.map(([id, t]) => [id, Math.round(t)]),
        findings: findingsCount,
        new: newCount,
        baseline: baselineNote,
        rules: rules.map((r, i) => {
            const c = counts[i] || 0;
            return {
                id: r.id,
                cat: r.cat,
                sev: r.sev,
                name: r.name,
                count: c,
                delta: prevCounts.has(r.id) ? c - prevCounts.get(r.id) : null,
            };
        }),
        metrics: {
            anyObject,
            file: mfHave ? { sync: mfSync, async: mfAsync } : null,
        },
        rule18: haveR18 ? {
            cols: ["module", "testFiles", "hostile", "nul", "limits", "mallocfail", "gc", "interrupt", "fuzz", "gaps"],
            rows: r18Rows.map((row) => {
                const c = row.split("\t");
                return [c[0], +c[1], +c[2], +c[3], +c[4], +c[5], +c[6], +c[7], +c[8], c[9] || ""];
            }),
        } : null,
        status: statusLines,
    };
    file.writeFile(outPath, JSON.stringify(obj, null, 1) + "\n");
}

export function newestList(root, deltaIndices, sortedResults) {
    const out = [];
    const used = new Set();
    for (let i = 0; i < deltaIndices.length && out.length < 10; i++) {
        out.push(deltaIndices[i]);
        used.add(deltaIndices[i]);
    }
    if (out.length < 10) {
        const seenFiles = new Set();
        const fl = [];
        for (let i = 0; i < sortedResults.length; i++) {
            const f = sortedResults[i].file;
            if (!seenFiles.has(f)) {
                seenFiles.add(f);
                fl.push({ file: f, idx: fl.length, mtime: mtimeMs(`${root}/${f}`) });
            }
        }
        fl.sort((a, b) => (b.mtime !== a.mtime ? b.mtime - a.mtime : a.idx - b.idx));
        for (let k = 0; k < fl.length && k < 10 && out.length < 10; k++) {
            const target = fl[k].file;
            for (let i = 0; i < sortedResults.length && out.length < 10; i++) {
                if (sortedResults[i].file === target && !used.has(i)) {
                    out.push(i);
                    used.add(i);
                }
            }
        }
    }
    return out.slice(0, 10);
}

export function writeSamples(outPath, root, want, rules, sortedResults, haveSet) {
    const chunks = [];
    for (let r = 0; r < rules.length; r++) {
        const byFile = new Map();
        const fileOrder = [];
        let h = 0;
        for (let i = 0; i < sortedResults.length; i++) {
            if (sortedResults[i].rule !== r) continue;
            h++;
            const f = sortedResults[i].file;
            let arr = byFile.get(f);
            if (!arr) { arr = []; byFile.set(f, arr); fileOrder.push(f); }
            arr.push(i);
        }
        if (!h) continue;
        const pick = [];
        for (let depth = 0; pick.length < want; depth++) {
            let more = false;
            for (let k = 0; k < fileOrder.length; k++) {
                const arr = byFile.get(fileOrder[k]);
                if (arr.length > depth) {
                    more = true;
                    if (pick.length < want) pick.push(arr[depth]);
                }
            }
            if (!more) break;
        }
        chunks.push(`==== ${rules[r].id} ${rules[r].name} (${h} hits, ${fileOrder.length} files)\n`);
        for (let k = 0; k < pick.length; k++) {
            const res = sortedResults[pick[k]];
            chunks.push(`--- ${res.file}:${res.line}  ${u16head(res.snip, 160)}\n`);
            if (!haveSet.has(res.file)) continue;
            const s = slurpSafe(`${root}/${res.file}`).text;
            const lines = s.split("\n");
            const a = Math.max(0, res.line - 2);
            const b = Math.min(lines.length, res.line + 1);
            for (let ns = a; ns < b; ns++) {
                const mark = ns === res.line - 1 ? ">" : " ";
                const num = String(ns + 1).padStart(5, " ");
                chunks.push(`${mark}${num} ${u16head(lines[ns], 150)}\n`);
            }
        }
    }
    file.writeFile(outPath, chunks.length ? chunks.join("") : "\n");
}
