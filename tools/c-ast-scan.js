#!/usr/bin/env dynajs
// Whole-codebase C17 AST + Call-Graph DoD optimization scanner built on DynaJS native modules:
// - dyna:mmapds: SyntaxTree (preorder SoA AST), CSRGraph (call graph), Interner, BitSet
// - dyna:file: glob + readFile + writeFile
//
// Usage:
//   ./dynajs tools/c-ast-scan.js --selftest
//   ./dynajs tools/c-ast-scan.js [dir_or_file ...]

import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { CSRGraph, Interner, BitSet } from "dyna:mmapds";
import { parseC17ToSyntaxTree, K } from "./c17-ast.js";

const argv = (sys.args ? sys.args() : (typeof scriptArgs !== "undefined" ? scriptArgs.slice(1) : []));

function collectCFiles(targets) {
    const out = [];
    const roots = targets.length ? targets : ["src/core"];
    for (const t of roots) {
        if (t.endsWith(".c")) {
            out.push(t);
        } else {
            const base = t.replace(/\/+$/, "");
            const matches = file.glob(`${base}/**/*.c`);
            for (const m of matches) {
                out.push(typeof m === "string" ? m : m.toString());
            }
        }
    }
    out.sort();
    return out;
}

function analyzeFile(pathStr, src, globalSym, funcToFile, fileFindings, callEdges) {
    const { tree, tLine, tText } = parseC17ToSyntaxTree(src, globalSym);

    const funcNodes = tree.ofKind(K.FuncDef);
    const funcNameAt = (nodeId) => {
        const fn = tree.ancestorOfKind(nodeId, K.FuncDef);
        if (fn < 0) return "<global>";
        return globalSym.get(tree.value(fn)) || "<anon>";
    };

    for (let fi = 0; fi < funcNodes.length; fi++) {
        const fn = funcNodes[fi];
        const fid = tree.value(fn);
        if (!funcToFile.has(fid)) funcToFile.set(fid, pathStr);
        const calls = tree.ofKind(K.CallExpr, fn);
        for (let ci = 0; ci < calls.length; ci++) {
            callEdges.push([fid, tree.value(calls[ci])]);
        }
    }

    const loops = [];
    for (const lk of [K.ForStmt, K.WhileStmt, K.DoStmt]) {
        const ns = tree.ofKind(lk);
        for (let i = 0; i < ns.length; i++) loops.push(ns[i]);
    }

    const loopSet = new Set(loops);

    for (let li = 0; li < loops.length; li++) {
        const loop = loops[li];
        const sp = tree.span(loop);
        const line = tLine[sp[0]] || 1;
        const fnName = funcNameAt(loop);

        // Determine if innermost loop
        let isInnermost = true;
        for (const lk of [K.ForStmt, K.WhileStmt, K.DoStmt]) {
            const nested = tree.ofKind(lk, loop);
            if (nested.length > (nested.length > 0 && nested[0] === loop ? 1 : 0)) {
                isInnermost = false;
                break;
            }
        }

        // Collect all symbol IDs modified inside this loop using native BitSet
        const modified = new BitSet();
        const assigns = tree.ofKind(K.AssignExpr, loop);
        for (let ai = 0; ai < assigns.length; ai++) {
            modified.set(tree.value(assigns[ai]));
        }

        // AST-1: Loop-invariant IfStmt inside loop
        const ifs = tree.ofKind(K.IfStmt, loop);
        for (let ii = 0; ii < ifs.length; ii++) {
            const ifNode = ifs[ii];
            // Only inspect ifs directly belonging to this loop (not a deeper nested loop)
            const encFor = tree.ancestorOfKind(ifNode, K.ForStmt);
            const encWhl = tree.ancestorOfKind(ifNode, K.WhileStmt);
            const encDo = tree.ancestorOfKind(ifNode, K.DoStmt);
            const nearest = Math.max(encFor, encWhl, encDo);
            if (nearest !== loop) continue;

            const conds = tree.ofKind(K.CondExpr, ifNode);
            if (conds.length === 0) continue;
            const cond = conds[0];
            // Skip conditions containing function calls or subscripts
            if (tree.ofKind(K.CallExpr, cond).length > 0 || tree.ofKind(K.SubscriptExpr, cond).length > 0) continue;
            const refs = tree.ofKind(K.CondRef, cond);
            if (refs.length === 0) continue;

            let allInvariant = true;
            const names = [];
            for (let ri = 0; ri < refs.length; ri++) {
                const sid = tree.value(refs[ri]);
                if (modified.get(sid)) {
                    allInvariant = false;
                    break;
                }
                const nm = globalSym.get(sid);
                if (nm && !names.includes(nm)) names.push(nm);
            }
            if (allInvariant && names.length > 0) {
                const isp = tree.span(ifNode);
                fileFindings.push({
                    rule: "ast-invariant-branch",
                    file: pathStr,
                    line: tLine[isp[0]] || line,
                    fn: fnName,
                    detail: `if(${names.join(",")}) never modified in loop (L${line}) -> unswitch loop`,
                });
            }
        }

        // AST-2: Alloc + Free churn in loop
        const allocs = tree.ofKind(K.AllocCall, loop);
        const frees = tree.ofKind(K.FreeCall, loop);
        if (allocs.length > 0 && frees.length > 0) {
            fileFindings.push({
                rule: "ast-alloc-churn",
                file: pathStr,
                line,
                fn: fnName,
                detail: `${globalSym.get(tree.value(allocs[0]))} + ${globalSym.get(tree.value(frees[0]))} per iteration -> hoist scratch/arena`,
            });
        } else if (isInnermost && allocs.length > 0) {
            fileFindings.push({
                rule: "ast-alloc-in-loop",
                file: pathStr,
                line,
                fn: fnName,
                detail: `${globalSym.get(tree.value(allocs[0]))} inside innermost loop -> pre-allocate/reserve`,
            });
        }

        // AST-3: Libm call inside innermost loop
        if (isInnermost) {
            const libms = tree.ofKind(K.LibmCall, loop);
            if (libms.length > 0) {
                fileFindings.push({
                    rule: "ast-libm-in-loop",
                    file: pathStr,
                    line,
                    fn: fnName,
                    detail: `${globalSym.get(tree.value(libms[0]))}() in innermost loop blocks auto-vectorization`,
                });
            }
            // AST-7: Division/modulo in innermost loop
            const divs = tree.ofKind(K.DivModExpr, loop);
            if (divs.length > 0) {
                const raw = tree.value(divs[0]);
                const isMod = (raw & 0x80000000) !== 0;
                const rhsLit = raw & 0x7FFFFFFF;
                if (rhsLit === 0) {
                    fileFindings.push({
                        rule: isMod ? "ast-mod-in-loop" : "ast-div-in-loop",
                        file: pathStr,
                        line,
                        fn: fnName,
                        detail: `variable ${isMod ? "%" : "/"} in innermost loop -> hoist reciprocal or power-of-2 mask`,
                    });
                }
            }
        }
    }

    return { nodes: tree.size, loops: loops.length, funcs: funcNodes.length, mem: tree.mmapStats().residentBytes };
}

function runSelftest() {
    const sample = `
void bad_loop(float* dst, const float* src, int n, int bps) {
    for (int i = 0; i < n; i++) {
        if (bps == 16) {
            dst[i] = src[i] * 2.0f;
        } else {
            dst[i] = src[i] * 3.0f;
        }
    }
}
void churn_loop(int n, int k) {
    for (int i = 0; i < n; i++) {
        void* p = malloc(64);
        double v = sin((double)i / (double)k);
        free(p);
    }
}
`;
    const sym = new Interner();
    const findings = [];
    const funcToFile = new Map();
    const edges = [];
    const st = analyzeFile("selftest.c", sample, sym, funcToFile, findings, edges);
    const rules = new Set(findings.map((f) => f.rule));
    const expected = ["ast-invariant-branch", "ast-alloc-churn", "ast-libm-in-loop", "ast-div-in-loop"];
    for (const r of expected) {
        if (!rules.has(r)) {
            throw new Error(`selftest FAILED: missing ${r}; got ${[...rules].join(",")}`);
        }
    }
    console.log(`c-ast-scan selftest: PASS (${st.nodes} AST nodes, ${st.mem} B native SyntaxTree, ${findings.length} findings: ${[...rules].join(", ")})`);
}

if (argv.includes("--selftest")) {
    runSelftest();
} else {
    const t0 = Date.now();
    const files = collectCFiles(argv.filter((a) => !a.startsWith("--")));
    const globalSym = new Interner();
    const funcToFile = new Map();
    const findings = [];
    const rawEdges = [];
    let totalNodes = 0, totalLoops = 0, totalFuncs = 0, totalAstBytes = 0;

    for (const f of files) {
        const src = file.readFile(new file.Path(f));
        const st = analyzeFile(f, src, globalSym, funcToFile, findings, rawEdges);
        totalNodes += st.nodes;
        totalLoops += st.loops;
        totalFuncs += st.funcs;
        totalAstBytes += st.mem;
    }

    // Build whole-codebase CSRGraph call graph
    const nodeCount = Math.max(1, globalSym.size);
    const csrEdges = rawEdges.filter(([u, v]) => u < nodeCount && v < nodeCount);
    const callGraph = new CSRGraph({ nodes: nodeCount, edges: csrEdges, directed: true });
    const dt = ((Date.now() - t0) / 1000).toFixed(2);

    const byRule = new Map();
    for (const f of findings) byRule.set(f.rule, (byRule.get(f.rule) || 0) + 1);

    console.log(`\n=== DYNAJS C17 SyntaxTree + CSRGraph AST SCAN ===`);
    console.log(`Files: ${files.length} | Functions: ${totalFuncs} | Loops: ${totalLoops} | AST nodes: ${totalNodes} (${(totalAstBytes / 1048576).toFixed(2)} MiB SoA)`);
    console.log(`Call graph (CSRGraph): ${callGraph.nodes} interned symbols, ${callGraph.edgeCount} call edges | Wall: ${dt}s`);
    console.log("Findings by AST rule:");
    for (const [r, c] of [...byRule.entries()].sort((a, b) => b[1] - a[1])) {
        console.log(`  ${String(c).padStart(5)}  ${r}`);
    }

    file.makeDir(new file.Path(".agent-work/ast-scan"), { recursive: true });
    const rows = ["rule\tfile\tline\tfunction\tsuggestion"];
    for (const f of findings) {
        rows.push(`${f.rule}\t${f.file}\t${f.line}\t${f.fn}\t${f.detail}`);
    }
    file.writeFile(new file.Path(".agent-work/ast-scan/findings.tsv"), rows.join("\n") + "\n");
    console.log(`Full report written to .agent-work/ast-scan/findings.tsv (${findings.length} rows)`);
}
