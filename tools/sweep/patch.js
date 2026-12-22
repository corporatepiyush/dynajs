// library: imported by tools/sweep.js
// The --patch merge guard (R6, R7, R8) and its selftest.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import { iw, ch, trim, u16head, scan } from "./lib.js";
import { fctx, clearFindings } from "./rules.js";
import { jctx, joinReset, slurpSafe, jraw, kitIn, runJoins } from "./joins.js";

function splitText(s) {
    return s.split("\n");
}

function headPath(l) {
    let p = l.slice(4);
    if (p.startsWith("a/") || p.startsWith("b/")) p = p.slice(2);
    const tab = p.indexOf("\t");
    if (tab !== -1) p = p.slice(0, tab);
    return p;
}

const RE_HUNK_HDR = /^@@ -([0-9]+)(?:,([0-9]+))? \+([0-9]+)(?:,([0-9]+))? @@/;

function hunkCounts(l) {
    const m = RE_HUNK_HDR.exec(l);
    if (!m) return null;
    return {
        os: parseInt(m[1], 10),
        rm: m[2] !== undefined ? parseInt(m[2], 10) : 1,
        ns: parseInt(m[3], 10),
        ad: m[4] !== undefined ? parseInt(m[4], 10) : 1,
    };
}

export function patchHunks(text) {
    const files = [];
    const seen = new Set();
    const plus = new Map();
    const minus = new Map();
    const openFile = (p) => {
        if (p && !seen.has(p)) { seen.add(p); files.push(p); }
        return p;
    };
    const lines = splitText(text);
    let rm = 0, ad = 0, cur = "";
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        if (rm > 0 || ad > 0) {
            const c = l[0];
            if (c === "+") { if (cur) plus.set(cur, (plus.get(cur) || "") + l.slice(1) + "\n"); ad--; }
            else if (c === "-") { if (cur) minus.set(cur, (minus.get(cur) || "") + l.slice(1) + "\n"); rm--; }
            else if (c === " " || l === "") { rm--; ad--; }
            else if (c !== "\\") { rm = 0; ad = 0; i--; }
            continue;
        }
        if (l.startsWith("diff --git ")) {
            const m = / b\/(.+)$/.exec(l);
            cur = openFile(m ? m[1] : "");
            continue;
        }
        if (l.startsWith("--- ") && i + 1 < lines.length && lines[i + 1].startsWith("+++ ")) {
            const nb = headPath(lines[i + 1]);
            const na = headPath(l);
            cur = openFile(nb && nb !== "/dev/null" ? nb : na);
            i++;
            continue;
        }
        const hc = hunkCounts(l);
        if (hc) { rm = hc.rm; ad = hc.ad; }
    }
    return { files, plus, minus };
}

export function patchBlocks(text) {
    const files = [];
    const seen = new Set();
    const ofFile = new Map();
    const lines = splitText(text);
    let rm = 0, ad = 0, cur = "", curBlock = null;
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        if (rm > 0 || ad > 0) {
            const c = l[0];
            if (c === "+") { curBlock.newLines.push(l.slice(1)); ad--; }
            else if (c === "-") { curBlock.oldLines.push(l.slice(1)); rm--; }
            else if (c === " " || l === "") { curBlock.oldLines.push(l.slice(1)); curBlock.newLines.push(l.slice(1)); rm--; ad--; }
            else if (c !== "\\") { rm = 0; ad = 0; i--; }
            continue;
        }
        if (l.startsWith("diff --git ")) {
            const m = / b\/(.+)$/.exec(l);
            cur = m ? m[1] : "";
            continue;
        }
        if (l.startsWith("--- ") && i + 1 < lines.length && lines[i + 1].startsWith("+++ ")) {
            const nb = headPath(lines[i + 1]);
            const na = headPath(l);
            cur = nb && nb !== "/dev/null" ? nb : na;
            i++;
            continue;
        }
        if (cur) {
            const hc = hunkCounts(l);
            if (hc) {
                rm = hc.rm;
                ad = hc.ad;
                curBlock = { os: hc.os, ns: hc.ns, oldLines: [], newLines: [] };
                if (!seen.has(cur)) { seen.add(cur); files.push(cur); ofFile.set(cur, []); }
                ofFile.get(cur).push(curBlock);
            }
        }
    }
    return { files, ofFile };
}

function blockMatches(ln, i, b, rev) {
    const want = rev ? b.newLines : b.oldLines;
    const len = want.length;
    if (i < 0 || i + len > ln.length) return false;
    for (let k = 0; k < len; k++) if (ln[i + k] !== want[k]) return false;
    return true;
}

export function applyAt(text, has, blocks, rev) {
    let ln = has ? splitText(text) : [];
    let delta = 0;
    for (let j = 0; j < blocks.length; j++) {
        const b = blocks[j];
        const fromLines = rev ? b.newLines : b.oldLines;
        const toLines = rev ? b.oldLines : b.newLines;
        const flen = fromLines.length;
        const tlen = toLines.length;
        let want = (rev ? b.ns : b.os) - (flen ? 1 : 0) + delta;
        if (want < 0) want = 0;
        let at = -1;
        for (let d = 0; at < 0 && (want - d >= 0 || want + d + flen <= ln.length); d++) {
            if (blockMatches(ln, want - d, b, rev)) at = want - d;
            else if (d && blockMatches(ln, want + d, b, rev)) at = want + d;
        }
        if (at < 0) return { ok: false, text: "" };
        ln = ln.slice(0, at).concat(toLines, ln.slice(at + flen));
        delta += tlen - flen;
    }
    return { ok: true, text: ln.join("\n") };
}

function makeImgReader(memTree, root) {
    return (p) => {
        if (memTree) {
            return memTree.has(p) ? { has: true, text: memTree.get(p) } : { has: false, text: "" };
        }
        if (!file.exists(`${root}/${p}`)) return { has: false, text: "" };
        const r = slurpSafe(`${root}/${p}`);
        return { has: r.ok, text: r.text };
    };
}

export function patchImages(ptext, imgRead) {
    const pb = patchBlocks(ptext);
    const lines = splitText(ptext);
    const renFrom = new Map();
    const renOrder = [];
    let rf = "", hasRen = false;
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        if (l.startsWith("diff --git ")) { rf = ""; hasRen = false; }
        else if (l.startsWith("rename from ")) { rf = l.slice(12); hasRen = true; }
        else if (l.startsWith("rename to ") && hasRen) {
            const rt = l.slice(10);
            if (!renFrom.has(rt)) renOrder.push(rt);
            renFrom.set(rt, rf);
        }
    }
    const order = [];
    const seenOrd = new Set();
    for (const f of pb.files) { order.push(f); seenOrd.add(f); }
    for (const f of renOrder) if (!seenOrd.has(f)) { order.push(f); seenOrd.add(f); }
    const ph = patchHunks(ptext);
    const images = new Map();
    const imgFiles = [];
    const addImg = (f, hasPre, pre, hasPost, post, mode, from) => {
        if (!images.has(f)) imgFiles.push(f);
        images.set(f, { file: f, hasPre, pre: hasPre ? pre : "", hasPost, post: hasPost ? post : "", mode, from });
    };
    for (let k = 0; k < order.length; k++) {
        const f = order[k];
        const blocks = pb.ofFile.get(f) || [];
        const from = renFrom.get(f) || "";
        let born = false, gone = false;
        for (let i = 0; i < lines.length - 1; i++) {
            if (!from && lines[i] === "--- /dev/null") {
                const s = lines[i + 1].replace(/\s+$/, "");
                if (s === `+++ b/${f}` || s === `+++ ${f}`) born = true;
            }
            if (lines[i] === `--- a/${f}` && lines[i + 1] === "+++ /dev/null") gone = true;
            if (lines[i] === `diff --git a/${f} b/${f}`) {
                for (let j = i + 1; j <= i + 4 && j < lines.length; j++) {
                    if (lines[j] === "+++ /dev/null") gone = true;
                }
            }
        }
        const atNew = imgRead(f);
        const atOld = from ? imgRead(from) : { has: false, text: "" };
        const base = from ? atOld : (born ? { has: false, text: "" } : atNew);
        const fwd = (base.has || born) ? applyAt(base.text, base.has, blocks, false) : { ok: false, text: "" };
        let back = (atNew.has && !gone) ? applyAt(atNew.text, true, blocks, true) : { ok: false, text: "" };
        if (fwd.ok && back.ok) {
            if (from) {
                if (atOld.has) back.ok = false;
            } else {
                const have = new Set(splitText(atNew.text));
                const pLines = (ph.plus.get(f) || "").split("\n").slice(0, -1);
                const mLines = (ph.minus.get(f) || "").split("\n").slice(0, -1);
                const ok = pLines.length > 0 && pLines.every((x) => have.has(x));
                const all = mLines.length > 0 && mLines.every((x) => have.has(x));
                if (!(ok && !all)) back.ok = false;
            }
        }
        let pre = "", post = "", mode = "hunks", hasPre = true;
        if (back.ok) {
            pre = back.text; post = atNew.text; mode = "applied";
        } else if (fwd.ok) {
            pre = base.text; hasPre = base.has; post = fwd.text; mode = "forward";
        } else {
            pre = blocks.map((b) => b.oldLines.join("\n")).join("\n\n");
            post = blocks.map((b) => b.newLines.join("\n")).join("\n\n");
            mode = "hunks";
        }
        if (from) {
            addImg(from, hasPre, pre, false, "", mode, "");
            addImg(f, false, "", !gone, post, mode, from);
        } else {
            addImg(f, born ? false : hasPre, pre, !gone, post, mode, "");
        }
    }
    return { files: imgFiles, map: images };
}

// ---- R6 merge guard ----
const RE_WORDS6 = /[A-Za-z_][A-Za-z0-9_.-]{5,}/g;
const RE_R6_TRIV = /^\s*([{}()[\];,]*|fi|done|esac|else|then|do|\*\/|\/\*\*?|#|\/\/|break;|return;|continue;)\s*$/;

function words6(s) {
    const set = new Set();
    const ord = [];
    const sc = scan(s, RE_WORDS6);
    for (let i = 0; i < sc.n; i++) {
        if (!set.has(sc.match[i])) { set.add(sc.match[i]); ord.push(sc.match[i]); }
    }
    return { set, ord };
}

function globKept(minus, w, pl) {
    const key = minus.split("\t")[0] || "";
    const toks = minus.split(/\s+/);
    let tok = "";
    for (let i = 0; i < toks.length && !tok; i++) if (toks[i].indexOf(w) !== -1) tok = toks[i];
    if (!tok) return false;
    for (let j = 0; j < pl.length; j++) {
        if ((pl[j].split("\t")[0] || "") !== key) continue;
        const e = pl[j].split(/\s+/).filter(Boolean);
        let hasGlob = false;
        for (let i = 0; i < e.length; i++) if (/[*{]/.test(e[i])) hasGlob = true;
        if (hasGlob && kitIn(e, tok)) return true;
    }
    return false;
}

export function mergeGuard(ptext, mergedList, imgRead) {
    const hits = [];
    const hasA = new Set();
    const added = new Map();
    const addW = new Map();
    for (let i = 0; i < mergedList.length; i++) {
        const mh = patchHunks(mergedList[i].text);
        for (let k = 0; k < mh.files.length; k++) {
            const f = mh.files[k];
            hasA.add(f);
            const pLines = (mh.plus.get(f) || "").split("\n").slice(0, -1);
            for (let j = 0; j < pLines.length; j++) {
                if (!RE_R6_TRIV.test(pLines[j])) added.set(`${f}\0${trim(pLines[j])}`, mergedList[i].name);
            }
            const was = words6(mh.minus.get(f) || "").set;
            const now = words6(mh.plus.get(f) || "").ord;
            for (let j = 0; j < now.length; j++) {
                if (!was.has(now[j])) addW.set(`${f}\0${now[j]}`, mergedList[i].name);
            }
        }
    }
    const ph = patchHunks(ptext);
    for (let k = 0; k < ph.files.length; k++) {
        const f = ph.files[k];
        if (!hasA.has(f)) continue;
        const mainRes = imgRead(f);
        if (!mainRes.has) continue;
        const main = mainRes.text;
        const mlSet = new Set(splitText(main).map(trim));
        const pl = (ph.plus.get(f) || "").split("\n").slice(0, -1);
        const mi = (ph.minus.get(f) || "").split("\n").slice(0, -1);
        const readd = new Set();
        const kept = new Set();
        for (let j = 0; j < pl.length; j++) {
            readd.add(trim(pl[j]));
            const s = (" " + pl[j]).replace(/\s!\S+/g, " ");
            for (const w of words6(s).ord) kept.add(w);
        }
        const seen = new Set();
        for (let j = 0; j < mi.length; j++) {
            const l = mi[j];
            const key = trim(l);
            const lwo = words6(l).ord;
            let replaced = false;
            for (let x = 0; x < pl.length && lwo.length && !replaced; x++) {
                const pw = words6(pl[x]).set;
                for (let y = 0; y < lwo.length; y++) if (pw.has(lwo[y])) { replaced = true; break; }
            }
            if (RE_R6_TRIV.test(l) || readd.has(key) || seen.has(`${f}\0${key}`)) continue;
            if (replaced) {
                let qual = false;
                for (let y = 0; y < lwo.length && !qual; y++) {
                    const w = lwo[y];
                    if (!kept.has(w) && addW.has(`${f}\0${w}`) && !globKept(l, w, pl)) qual = true;
                }
                if (!qual) continue;
            }
            if (added.has(`${f}\0${key}`) && mlSet.has(key)) {
                seen.add(`${f}\0${key}`);
                hits.push({ file: f, line: key, by: added.get(`${f}\0${key}`) });
            }
        }
        const mw = words6(main).set;
        const mio = words6(ph.minus.get(f) || "").ord;
        for (let j = 0; j < mio.length; j++) {
            const w = mio[j];
            if (kept.has(w) || !mw.has(w) || !addW.has(`${f}\0${w}`)) continue;
            if (!/[-./]/.test(w)) {
                let cnt = 0, off = 0;
                while (cnt < 3) {
                    const p = main.indexOf(w, off);
                    if (p === -1) break;
                    cnt++;
                    off = p + w.length;
                }
                if (cnt > 2) continue;
            }
            let skip = false;
            for (let x = 0; x < mi.length && !skip; x++) if (mi[x].indexOf(w) !== -1 && globKept(mi[x], w, pl)) skip = true;
            for (let o = 0; o < hits.length && !skip; o++) if (hits[o].file === f && hits[o].line.indexOf(w) !== -1) skip = true;
            if (skip) continue;
            hits.push({ file: f, line: `word ${w}`, by: addW.get(`${f}\0${w}`) });
        }
    }
    return hits;
}

// ---- merges.tsv matching ----
function findPatchesRec(dir, depth, since, skip, out) {
    let entries;
    try { entries = file.readDir(dir); } catch { return; }
    for (let i = 0; i < entries.length; i++) {
        const e = entries[i];
        const p = `${dir}/${e.name}`;
        if (e.isDir && depth < 3 && !/^(src|tests|tools|deps|corpus|node_modules|logs|asan-out|sweep|\.)/.test(e.name)) {
            findPatchesRec(p, depth + 1, since, skip, out);
        } else if (e.isFile && e.name.endsWith(".patch") && p !== skip) {
            try {
                if (file.stat(p).mtimeMs / 1000 >= since) out.push(p);
            } catch {}
        }
    }
}

function sortedPatches(aw, since, skip) {
    const out = [];
    findPatchesRec(aw, 0, since, skip, out);
    out.sort();
    return out;
}

function mergeTokens(name) {
    const s = name.replace(/\([^)]*\)/g, " ").toLowerCase();
    const parts = s.split(/[\s,]+/).filter(Boolean);
    const out = [];
    let prev = "";
    for (let i = 0; i < parts.length; i++) {
        const bs = parts[i].split("+");
        for (let j = 0; j < bs.length; j++) {
            const t = bs[j];
            if (!t || /^[0-9][0-9.-]*$/.test(t)) continue;
            let m = /\.\.[a-z]*([0-9]+)$/.exec(t);
            if (m) {
                const L = t.slice(0, m.index);
                const b = parseInt(m[1], 10);
                const am = /([0-9]+)$/.exec(L);
                if (am) {
                    const a = parseInt(am[1], 10);
                    const pre = L.slice(0, am.index);
                    for (let k = a; k <= b && k - a < 20; k++) out.push(pre + k);
                    prev = pre + b;
                    continue;
                }
            }
            m = /-([0-9]+)$/.exec(t);
            if (m) {
                const L = t.slice(0, m.index);
                const b = parseInt(m[1], 10);
                const am = /([0-9]+)$/.exec(L);
                if (am) {
                    const a = parseInt(am[1], 10);
                    const pre = L.slice(0, am.index);
                    if (/^[a-z][A-Za-z0-9_-]*$/.test(pre) && b > a) {
                        for (let k = a; k <= b && k - a < 20; k++) out.push(pre + k);
                        prev = pre + b;
                        continue;
                    }
                }
            }
            if (prev && prev.indexOf("-") !== -1 && t.indexOf("-") === -1 && t.length <= 3) {
                out.push(prev.replace(/-[^-]*$/, "") + "-" + t);
            }
            out.push(t);
            prev = t;
        }
    }
    return out;
}

function stemMatches(stem, t) {
    const long = t.length >= 3;
    return (long && stem === t) || (long && stem.startsWith(t + "-")) || (/[0-9]/.test(stem) && t.endsWith("-" + stem)) || (long && stem.endsWith("-" + t));
}

export function daySecs(d) {
    return Math.floor(Date.parse(`${d}T00:00:00Z`) / 1000);
}

const RE_PATCH_PATH = /[A-Za-z0-9_./-]+\.patch/g;

export function createMergedMatcher(tsv, since) {
    const rows = [];
    const paths = [];
    const lines = tsv.split("\n");
    for (let i = 0; i < lines.length; i++) {
        const c = lines[i].split("\t");
        if (c.length < 2 || !/^[0-9]{4}-[0-9]{2}-[0-9]{2}$/.test(c[0]) || daySecs(c[0]) < since - 86400) continue;
        const sc = scan(lines[i], RE_PATCH_PATH);
        let ex = false;
        for (let k = 0; k < sc.n; k++) {
            let x = sc.match[k];
            while (iw(ch(lines[i], sc.pos[k] + x.length))) {
                const sub = /^(.*\.patch)/.exec(x.slice(0, -1));
                if (!sub) break;
                x = sub[1];
            }
            if (iw(ch(lines[i], sc.pos[k] + x.length))) continue;
            paths.push(x.replace(/^\.\//, ""));
            ex = true;
        }
        rows.push({ name: c[1], toks: mergeTokens(c[1]), hit: ex });
    }
    return {
        isMerged(p) {
            const stem = p.replace(/^.*\//, "").replace(/\.patch$/, "").toLowerCase();
            for (let i = 0; i < paths.length; i++) if (p === paths[i] || p.endsWith("/" + paths[i])) return true;
            let any = false;
            for (let r = 0; r < rows.length; r++) {
                for (let j = 0; j < rows[r].toks.length; j++) {
                    if (stemMatches(stem, rows[r].toks[j])) { rows[r].hit = true; any = true; break; }
                }
            }
            return any;
        },
        unmatched(sep) {
            const list = [];
            for (let r = 0; r < rows.length; r++) if (!rows[r].hit) list.push(rows[r].name);
            return { count: list.length, text: list.join(sep) };
        },
    };
}

// ---- R7 apply check ----
function gitOk(dir, args) {
    try {
        const res = sys.exec("git", ["-C", dir, ...args], { timeoutMs: 60000, stdout: "ignore", stderr: "ignore" });
        return res.code === 0 && !res.timedOut;
    } catch {
        return false;
    }
}

function r7ApplyDisk(root, tmp, cand, mode, revtext, revfiles) {
    file.removeAll(tmp);
    file.makeDir(tmp, { recursive: true });
    file.writeFile(`${tmp}/cand.patch`, cand);
    if (mode === "") return gitOk(root, ["apply", "--check", `${tmp}/cand.patch`]);
    if (mode === "applied") return gitOk(root, ["apply", "-R", "--check", `${tmp}/cand.patch`]);
    const tree = `${tmp}/tree`;
    file.makeDir(tree, { recursive: true });
    gitOk(tree, ["init", "-q", "."]);
    const ph = patchHunks(cand);
    const allFiles = [...ph.files, ...revfiles];
    const seen = new Set();
    for (let i = 0; i < allFiles.length; i++) {
        const f = allFiles[i];
        if (seen.has(f) || !file.exists(`${root}/${f}`)) continue;
        seen.add(f);
        const r = slurpSafe(`${root}/${f}`);
        if (!r.ok) continue;
        const dst = `${tree}/${f}`;
        const slash = dst.lastIndexOf("/");
        if (slash > 0) file.makeDir(dst.slice(0, slash), { recursive: true });
        file.writeFile(dst, r.text);
    }
    file.writeFile(`${tmp}/rev.patch`, revtext);
    const incArgs = revfiles.map((f) => `--include=${f}`);
    if (!gitOk(tree, ["apply", "-R", ...incArgs, `${tmp}/rev.patch`])) return false;
    return gitOk(tree, ["apply", "--check", `${tmp}/cand.patch`]);
}

function memApplyFile(text, has, blocks, rev) {
    let ln = has ? splitText(text) : [];
    for (let j = 0; j < blocks.length; j++) {
        const b = blocks[j];
        const flen = rev ? b.newLines.length : b.oldLines.length;
        const toLines = rev ? b.oldLines : b.newLines;
        let at = -1;
        for (let i = 0; i + flen <= ln.length && at < 0; i++) {
            if (blockMatches(ln, i, b, rev)) at = i;
        }
        if (at < 0) return { ok: false, text: "" };
        ln = ln.slice(0, at).concat(toLines, ln.slice(at + flen));
    }
    return { ok: true, text: ln.join("\n") };
}

function memApplyText(inMap, cand, rev, onlySet) {
    const out = new Map(inMap);
    const pb = patchBlocks(cand);
    for (let i = 0; i < pb.files.length; i++) {
        const f = pb.files[i];
        if (onlySet && !onlySet.has(f)) continue;
        const res = memApplyFile(out.get(f) || "", out.has(f), pb.ofFile.get(f), rev);
        if (!res.ok) return null;
        out.set(f, res.text);
    }
    return out;
}

export function r7Check(cand, mergedList, ctx) {
    const testApply = (mode, revtext, revfiles) => {
        if (!ctx.memMain) return r7ApplyDisk(ctx.root, ctx.tmp, cand, mode, revtext, revfiles);
        if (mode === "applied") return memApplyText(ctx.memMain, cand, true, null) !== null;
        if (mode === "") return memApplyText(ctx.memMain, cand, false, null) !== null;
        const t = memApplyText(ctx.memMain, revtext, true, new Set(revfiles));
        return t !== null && memApplyText(t, cand, false, null) !== null;
    };
    if (testApply("", "", []) || testApply("applied", "", [])) return "";
    const set = new Set(patchHunks(cand).files);
    for (let k = 0; k < mergedList.length; k++) {
        const mf = patchHunks(mergedList[k].text).files.filter((f) => set.has(f));
        if (mf.length && testApply("rev", mergedList[k].text, mf)) return `cumulative ${mergedList[k].name}`;
    }
    return "noapply";
}

// ---- R8 analyze worker + patchGuard ----
export function analyzeWorker(root, listp, outp, drv) {
    joinReset();
    jctx.root = root;
    jctx.agentTree = /\/\.agent-work\/work[^/]*$/.test(root);
    const sList = [];
    const lines = file.readFile(listp).split("\n");
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        if (c[0] === "F") { jctx.files.push(c[1]); jctx.have.add(c[1]); }
        else if (c[0] === "P") jctx.paths.push(c[1]);
        else if (c[0] === "G") { jctx.haveGit = true; if (c[1]) jctx.gitFiles.push(c[1]); }
        else if (c[0] === "O") jctx.ovr.set(c[1], c[2]);
        else if (c[0] === "S") sList.push(c[1]);
    }
    drv.setOnly("");
    drv.buildActive();
    const out = [];
    for (let i = 0; i < sList.length; i++) {
        clearFindings();
        drv.scanFile(sList[i], jraw(sList[i]));
        for (let k = 0; k < fctx.findings.length; k++) {
            const fn = fctx.findings[k];
            out.push(`L\t${sList[i]}\t${fn.rule}\t${fn.line}\t${fn.snip}`);
        }
    }
    const jout = [];
    jctx.isWanted = (id) => drv.wantedId(id);
    jctx.emitResult = (id, p, ln, snip, sev) => {
        const r = drv.ruleIdx(id);
        jout.push({ r, id, p, ln, snip, sev: sev || drv.rules[r].sev });
    };
    runJoins(drv.JOINS_ALL);
    const subOrder = ["E03", "E09", "E06", "E08"];
    for (let i = 0; i < jout.length; i++) {
        const item = jout[i];
        if (subOrder.includes(item.id)) {
            const buckets = { E03: [], E09: [], E06: [], E08: [] };
            while (i < jout.length && subOrder.includes(jout[i].id)) {
                const x = jout[i];
                buckets[x.id].push(`J\t${x.r}\t${x.p}\t${x.ln}\t${x.snip}\t${x.sev}`);
                i++;
            }
            for (const sid of subOrder) for (const row of buckets[sid]) out.push(row);
            i--;
            continue;
        }
        out.push(`J\t${item.r}\t${item.p}\t${item.ln}\t${item.snip}\t${item.sev}`);
    }
    out.push("E");
    file.writeFile(outp, out.join("\n") + "\n");
    return 0;
}

function writeSideList(side, listp, tmp, imgs, walked, gitFiles) {
    const out = [];
    const del = new Set();
    for (let i = 0; i < imgs.files.length; i++) {
        const f = imgs.files[i];
        const im = imgs.map.get(f);
        const has = side === "pre" ? im.hasPre : im.hasPost;
        if (!has) del.add(f);
        else {
            const src = `${tmp}/${side}.${i}`;
            file.writeFile(src, side === "pre" ? im.pre : im.post);
            out.push(`O\t${f}\t${src}`);
        }
    }
    const haveF = new Set();
    const haveP = new Set();
    const haveG = new Set();
    for (const f of walked.files) { haveF.add(f); if (!del.has(f)) out.push(`F\t${f}`); }
    for (const p of walked.paths) { haveP.add(p); if (!del.has(p)) out.push(`P\t${p}`); }
    out.push("G\t");
    for (const g of gitFiles) { haveG.add(g); if (!del.has(g)) out.push(`G\t${g}`); }
    for (const f of imgs.files) {
        if (del.has(f)) continue;
        if (!haveF.has(f)) out.push(`F\t${f}`);
        if (!haveP.has(f)) out.push(`P\t${f}`);
        if (!haveG.has(f)) out.push(`G\t${f}`);
        out.push(`S\t${f}`);
    }
    file.writeFile(listp, out.join("\n") + "\n");
}

function readSideOut(side, outp, die) {
    const r = slurpSafe(outp);
    if (!r.ok) die(`the ${side} analyze worker output is incomplete`);
    const lines = r.text.split("\n");
    const byFile = new Map();
    const joins = [];
    let done = false;
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        if (c[0] === "L") {
            let arr = byFile.get(c[1]);
            if (!arr) { arr = []; byFile.set(c[1], arr); }
            arr.push({ rule: parseInt(c[2], 10), line: parseInt(c[3], 10), snip: c[4] || "" });
        } else if (c[0] === "J") {
            joins.push({ rule: parseInt(c[1], 10), file: c[2], line: parseInt(c[3], 10), snip: c[4] || "", sev: c[5] || "" });
        } else if (c[0] === "E") {
            done = true;
        }
    }
    if (!done) die(`the ${side} analyze worker output is incomplete`);
    return { byFile, joins };
}

function sideFindings(side, outp, imgs, walked, lineRes, drv) {
    const sd = readSideOut(side, outp, drv.die);
    const out = [];
    const del = new Set();
    for (const f of imgs.files) {
        const im = imgs.map.get(f);
        if (!(side === "pre" ? im.hasPre : im.hasPost)) del.add(f);
    }
    const pushFileRows = (f) => {
        const rows = sd.byFile.get(f);
        if (!rows) return;
        for (let j = 0; j < rows.length; j++) {
            out.push({ rule: rows[j].rule, file: f, line: rows[j].line, snip: rows[j].snip, sev: drv.rules[rows[j].rule].sev });
        }
    };
    const haveF = new Set();
    for (let i = 0; i < walked.files.length; i++) {
        const f = walked.files[i];
        haveF.add(f);
        if (del.has(f)) continue;
        if (imgs.map.has(f)) { pushFileRows(f); continue; }
        const lr = lineRes.get(i);
        if (!lr) continue;
        for (let j = 0; j < lr.length; j++) {
            out.push({ rule: lr[j].rule, file: f, line: lr[j].line, snip: lr[j].snip, sev: drv.rules[lr[j].rule].sev });
        }
    }
    for (const f of imgs.files) if (!del.has(f) && !haveF.has(f)) pushFileRows(f);
    for (const jr of sd.joins) out.push(jr);
    return out;
}

function markNew(preFindings, postFindings, imgs, drv) {
    const preKeys = new Set(drv.makeKeys(preFindings));
    const ren = new Map();
    for (const f of imgs.files) {
        const im = imgs.map.get(f);
        if (im.from) ren.set(f, im.from);
    }
    const mapped = postFindings.map((x) => ({
        rule: x.rule,
        file: ren.get(x.file) || x.file,
        snip: x.snip,
    }));
    const postKeys = drv.makeKeys(mapped);
    const out = [];
    for (let i = 0; i < postFindings.length; i++) {
        if (!preKeys.has(postKeys[i])) out.push(postFindings[i]);
    }
    return out;
}

export async function patchGuard(patchf, sinceOpt, root, aw, outOpt, drv) {
    const t0 = posix.now();
    if (!file.exists(patchf)) drv.die(`--patch: cannot read ${patchf}`);
    const pr = slurpSafe(patchf);
    if (!pr.ok) drv.die(`--patch: cannot read ${patchf}`);
    const ptext = pr.text;
    let since;
    if (sinceOpt) {
        if (!/^[0-9]{4}-[0-9]{2}-[0-9]{2}$/.test(sinceOpt)) drv.die("--since wants YYYY-MM-DD");
        since = daySecs(sinceOpt);
    } else {
        since = Math.floor(Date.now() / 1000) - 3 * 86400;
    }
    const self = patchf.startsWith("/") ? patchf : `${sys.cwd()}/${patchf}`;
    const selfDir = self.replace(/\/[^/]*$/, "");
    const mergesText = file.exists(`${aw}/merges.tsv`) ? slurpSafe(`${aw}/merges.tsv`).text : "";
    const matcher = createMergedMatcher(mergesText, since);
    const diskPatches = sortedPatches(aw, since, self);
    const mergedForR6 = [];
    let foundOnDisk = 0;
    for (let i = 0; i < diskPatches.length; i++) {
        const p = diskPatches[i];
        const d = p.replace(/\/[^/]*$/, "");
        if (d === selfDir) continue;
        foundOnDisk++;
        if (!matcher.isMerged(p)) continue;
        mergedForR6.push({
            name: p.startsWith(aw + "/") ? p.slice(aw.length + 1) : p,
            text: slurpSafe(p).text,
        });
    }
    const um = matcher.unmatched(" | ");
    if (um.count) {
        print(`R6 note: ${um.count} merges.tsv row(s) since --since matched no *.patch on disk (their adds are not guarded): ${um.text}`);
    }
    const imgRead = makeImgReader(null, root);
    const hits = mergeGuard(ptext, mergedForR6, imgRead);
    for (const h of hits) print(`R6\t${h.file}\t${u16head(h.line, 160)}\tadded by ${h.by}`);

    const outBase = outOpt ? (outOpt.startsWith("/") ? outOpt : `${sys.cwd()}/${outOpt}`) : `${aw}/sweep`;
    const r7Tmp = `${outBase}/r7`;
    const mergedForR7 = [];
    for (let i = 0; i < diskPatches.length; i++) {
        if (!matcher.isMerged(diskPatches[i])) continue;
        mergedForR7.push({
            name: diskPatches[i].startsWith(aw + "/") ? diskPatches[i].slice(aw.length + 1) : diskPatches[i],
            text: slurpSafe(diskPatches[i]).text,
        });
    }
    const r7 = r7Check(ptext, mergedForR7, { root, tmp: r7Tmp, memMain: null });
    file.removeAll(r7Tmp);
    if (r7) {
        print(r7.startsWith("cumulative ")
            ? `R7 cumulative: patch includes merged ${r7.slice(11)} (recut it against main)`
            : `R7 does not apply: git apply --check fails on ${root} and no merged patch of the last days explains it`);
    }
    const sinceDate = new Date(since * 1000).toISOString().slice(0, 10);
    print(`sweep --patch: ${hits.length} removed line(s) that a merged patch added; ${mergedForR6.length} merged patch(es) (of ${foundOnDisk} on disk, per merges.tsv) since ${sinceDate}; ${Math.round(posix.now() - t0)} ms`);

    const t8 = posix.now();
    const walked = drv.walkAll(root);
    const imgs = patchImages(ptext, imgRead);
    drv.initJoinContext(root, aw, walked);
    const tmp = `${outBase}/.patch-${sys.pid()}`;
    drv.setShardTmp(tmp);
    file.makeDir(tmp, { recursive: true });
    drv.setOnly("");
    drv.buildActive();

    const preList = `${tmp}/pre.list`;
    const postList = `${tmp}/post.list`;
    writeSideList("pre", preList, tmp, imgs, walked, jctx.gitFiles);
    writeSideList("post", postList, tmp, imgs, walked, jctx.gitFiles);

    const pPre = drv.spawnSelf(["__analyze", root, preList, `${tmp}/pre.out`]);
    const pPost = drv.spawnSelf(["__analyze", root, postList, `${tmp}/post.out`]);
    const shardProcs = drv.startShards(root, walked, 2, "", tmp);

    const [rPre, rPost, shardOk] = await Promise.all([
        pPre.wait(),
        pPost.wait(),
        drv.finishShardsKeep(shardProcs, tmp),
    ]);
    drv.setShardTmp("");
    if (rPre.code !== 0 || rPost.code !== 0 || !shardOk.ok) {
        file.removeAll(tmp);
        drv.die("an analyze worker failed");
    }
    const preFindings = sideFindings("pre", `${tmp}/pre.out`, imgs, walked, shardOk.lineRes, drv);
    const postFindings = sideFindings("post", `${tmp}/post.out`, imgs, walked, shardOk.lineRes, drv);
    file.removeAll(tmp);
    const newList = markNew(preFindings, postFindings, imgs, drv);
    let bad8 = 0;
    for (const f of newList) {
        if (f.sev !== "info") bad8++;
        const rule = drv.rules[f.rule];
        print(`R8\t${rule.id}\t${f.sev}\t${f.file}:${f.line}\t${u16head(f.snip, 160)}\t${u16head(rule.hint, 140)}`);
    }
    const mc = new Map();
    const mo = [];
    for (const f of imgs.files) {
        const m = imgs.map.get(f).mode;
        if (!mc.has(m)) { mc.set(m, 0); mo.push(m); }
        mc.set(m, mc.get(m) + 1);
    }
    const modes = mo.map((m) => `"${m}":${mc.get(m)}`).join(",");
    print(`sweep --patch R8: ${newList.length} finding(s) the patch introduces (${bad8} blocking, every rule and join, pre vs post image) over ${imgs.files.length} file(s) {${modes}}; ${Math.round(posix.now() - t8)} ms`);
    return (hits.length || r7 || bad8) ? 1 : 0;
}

// ---- Patch selftest ----
function recPairs(fields, idx) {
    const n = parseInt(fields[idx], 10);
    const out = [];
    for (let k = 0; k < n; k++) {
        out.push({ name: fields[idx + 1 + 2 * k], text: fields[idx + 2 + 2 * k] });
    }
    return out;
}

function sideMem(side, gf, treePairs, imgs, drv) {
    joinReset();
    jctx.memMode = true;
    for (const { name, text } of treePairs) jctx.mem.set(name, text);
    const del = new Set();
    for (const f of imgs.files) {
        const im = imgs.map.get(f);
        if (!(side === "pre" ? im.hasPre : im.hasPost)) del.add(f);
        else jctx.mem.set(f, side === "pre" ? im.pre : im.post);
    }
    const have = new Set();
    for (const { name } of treePairs) { have.add(name); if (!del.has(name)) jctx.files.push(name); }
    for (const f of imgs.files) if (!del.has(f) && !have.has(f)) jctx.files.push(f);
    jctx.haveGit = !!gf;
    for (const f of jctx.files) {
        jctx.paths.push(f);
        jctx.have.add(f);
        if (gf) jctx.gitFiles.push(f);
    }
    drv.setOnly("");
    drv.buildActive();
    const out = [];
    for (const f of jctx.files) {
        clearFindings();
        drv.scanFile(f, jctx.mem.get(f) || "");
        for (const fn of fctx.findings) {
            out.push({ rule: fn.rule, file: f, line: fn.line, snip: fn.snip, sev: drv.rules[fn.rule].sev });
        }
    }
    jctx.isWanted = (id) => drv.wantedId(id);
    jctx.emitResult = (id, p, ln, snip, sev) => {
        const r = drv.ruleIdx(id);
        out.push({ rule: r, file: p, line: ln, snip, sev: sev || drv.rules[r].sev });
    };
    runJoins(drv.JOINS_ALL);
    return out;
}

export function selftestPatch(dir, check, drv) {
    const f = `${dir}/sweep/fixtures-patch.dat`;
    const r = slurpSafe(f);
    const seen = { r8: 0, r6: 0, r7: 0, mf: 0, mftsv: 0 };
    let matcher = null;
    if (r.ok) {
        const lines = r.text.split("\n");
        for (let li = 0; li < lines.length; li++) {
            const rec = lines[li];
            if (!rec) continue;
            const fields = rec.split("\x1f").map((x) => x.replace(/\x1d/g, "\n"));
            const kind = fields[0];
            seen[kind] = (seen[kind] || 0) + 1;
            const name = fields[1];
            if (kind === "r8") {
                const treePairs = recPairs(fields, 6);
                const treeMap = new Map(treePairs.map((x) => [x.name, x.text]));
                const imgs = patchImages(fields[fields.length - 1], makeImgReader(treeMap, ""));
                const pre = sideMem("pre", parseInt(fields[5], 10), treePairs, imgs, drv);
                const post = sideMem("post", parseInt(fields[5], 10), treePairs, imgs, drv);
                const nw = markNew(pre, post, imgs, drv);
                let got = 0;
                for (const x of nw) if (fields[2] === "*" || drv.rules[x.rule].id === fields[2]) got++;
                const modes = imgs.files.map((fn) => imgs.map.get(fn).mode).join(",");
                check(got === parseInt(fields[3], 10) && modes === fields[4], `R8 ${name}: want ${fields[3]} ${fields[2]} (${fields[4]}) got ${got} (${modes})`);
            } else if (kind === "r6" || kind === "r7") {
                const want = fields[2];
                const merged = recPairs(fields, 3);
                const treePairs = recPairs(fields, 4 + 2 * merged.length);
                const treeMap = new Map(treePairs.map((x) => [x.name, x.text]));
                if (kind === "r6") {
                    const got = mergeGuard(fields[fields.length - 1], merged, makeImgReader(treeMap, "")).length;
                    check(got === parseInt(want, 10), `R6 ${name}: want ${want} got ${got}`);
                } else {
                    const got = r7Check(fields[fields.length - 1], merged, { root: "", tmp: "", memMain: treeMap });
                    check(got === want, `R7 ${name}: want ${want} got ${got}`);
                }
            } else if (kind === "mftsv") {
                matcher = createMergedMatcher(fields[1], daySecs("2026-11-26"));
            } else if (kind === "mf") {
                const got = matcher.isMerged(fields[1]) ? 1 : 0;
                check(got === parseInt(fields[2], 10), `R6 merged filter ${fields[1]}: want ${fields[2]}`);
            }
        }
    }
    check(r.ok && seen.r8 > 10 && seen.r6 > 8 && seen.r7 > 4 && seen.mf > 10 && seen.mftsv === 1, `patch fixtures incomplete in ${f}`);
    check(matcher && matcher.unmatched(",").text === "never-on-disk", `R6 unmatched merges rows: ${matcher ? matcher.unmatched(",").text : ""}`);

    const D = "diff --git a/src/core/r.c b/src/core/r.c\n--- a/src/core/r.c\n+++ b/src/core/r.c\n";
    const REP = "int a;\n{\n    return 0;\n}\nint b;\n{\n    return 0;\n}\n";
    const WANT = "int a;\n{\n    return 0;\n}\nint b;\n{\n    return 1;\n}\n";
    const WANT2 = "int a;\nint c;\n{\n    return 0;\n}\nint b;\n{\n    return 1;\n}\n";
    const pb1 = patchBlocks(D + "@@ -6,3 +6,3 @@\n {\n-    return 0;\n+    return 1;\n }\n");
    const rp = pb1.ofFile.get("src/core/r.c");
    check(applyAt(REP, true, rp, false).text === WANT, "applyAt: a hunk lands at its @@ line, not the first matching context");
    check(applyAt(WANT, true, rp, true).text === REP, "applyAt: a reverse hunk lands at its @@ line");
    check(applyAt("x\n" + REP, true, rp, false).text === "x\n" + WANT, "applyAt: drifted file, nearest match wins");
    const pb2 = patchBlocks(D + "@@ -1,3 +1,4 @@\n int a;\n+int c;\n {\n     return 0;\n@@ -6,3 +7,3 @@\n {\n-    return 0;\n+    return 1;\n }\n");
    const rp2 = pb2.ofFile.get("src/core/r.c");
    check(applyAt(REP, true, rp2, false).text === WANT2, "applyAt: the second hunk is offset by the first");
    check(applyAt(WANT2, true, rp2, true).text === REP, "applyAt: reverse of two hunks");
    check(
        drv.runOne("G01", "tools/sweep.js", "dynajsc\n") === 0 &&
        drv.runOne("G01", "tools/sweep/rules.js", "dynajsc\n") === 0 &&
        drv.runOne("G01", "tools/other.js", "dynajsc\n") === 1,
        "G01 exempts the sweep's own sources only",
    );
    joinReset();
}
