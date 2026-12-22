// library: imported by tools/codegraph/cg-graph.js for --csv and -m csv export from the binary store
import * as file from "dyna:file";
import {
    EDGE_ARG, EDGE_DOES, EDGE_FLOW, EDGE_FLOW_DEFAULT, EDGE_FLOW_EXIT, EDGE_FLOW_EXIT_DEFAULT,
    EDGE_LBODY, EDGE_LCOND, EDGE_REFERS_A, EDGE_REFERS_R, EDGE_REFERS_W,
    EDGE_TO_RW, EDGE_TO_WHEN, FLAG_INNER, FLAG_LOOP, FLAG_STMT,
    loadChunk, readBin,
} from "./cg-store.js";

function q(s) {
    const str = String(s);
    return str.indexOf('"') < 0 ? '"' + str + '"' : '"' + str.replace(/"/g, '""') + '"';
}
function qOpt(s) {
    return s === "" ? "" : q(s);
}

const PATH_KINDS = new Set(["FuncDef", "Call", "For", "While", "Do", "Goto", "Label"]);

function readHeaders(here) {
    const hdr = new Map();
    const lines = file.readFile(here + "/cg-headers.tsv").split("\n");
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        if (!l) continue;
        const bar = l.indexOf("|");
        hdr.set(l.slice(0, bar), l.slice(bar + 1));
    }
    return hdr;
}

function makeWriter(outDir, hdr, counts) {
    const writers = new Map();
    function get(tbl) {
        let e = writers.get(tbl);
        if (!e) {
            const w = new file.FileWriter(outDir + "/" + tbl + ".csv", { bufferSize: 262144 });
            w.write((hdr.get(tbl) || ":START_ID,:END_ID") + "\n");
            e = { w, buf: new Array(512), len: 0, n: 0 };
            writers.set(tbl, e);
        }
        return e;
    }
    return {
        row(tbl, line) {
            const e = get(tbl);
            e.buf[e.len++] = line;
            e.n++;
            if (e.len === 512) {
                e.w.write(e.buf.join("\n") + "\n");
                e.len = 0;
            }
        },
        closeAll(flush = true) {
            let firstErr = null;
            for (const [tbl, e] of writers) {
                try {
                    if (flush && e.len > 0) e.w.write(e.buf.slice(0, e.len).join("\n") + "\n");
                } catch (err) {
                    if (!firstErr) firstErr = err;
                }
                try { e.w.close(); } catch (err) { if (!firstErr) firstErr = err; }
                counts.set(tbl, e.n);
            }
            writers.clear();
            if (flush && firstErr) throw firstErr;
        },
    };
}

export function exportCsvFromStore(outDir, here, nch) {
    for (const e of file.readDir(outDir)) {
        if ((e.name.startsWith("node_") || e.name.startsWith("rel_")) && e.name.endsWith(".csv")) {
            file.remove(outDir + "/" + e.name);
        }
    }
    if (file.exists(outDir + "/cg.manifest")) file.remove(outDir + "/cg.manifest");

    const hdr = readHeaders(here);
    const counts = new Map();
    const out = makeWriter(outDir, hdr, counts);
    const storeDir = outDir + "/store";
    let ok = false;
    try {

    // Export AST chunks
    for (let k = 1; k <= nch; k++) {
        const ch = loadChunk(storeDir + "/c" + k);
        const { nNodes, tree, auxGraph, interner, nodeId, flags, nameId, opId, ops, rootU, rootFileNo, rootPathId } = ch;
        if (nNodes > 0 && tree) {
            const kinds = tree.kinds;
            const roles = tree.roles;
            const parentCol = tree.column("parent");
            const kindCol = tree.column("kind");
            const roleCol = tree.column("role");
            const endCol = tree.column("end");
            const depthCol = tree.column("depth");
            const lineCol = tree.column("tok");
            const fidCol = tree.column("value");
            const childCount = new Uint32Array(nNodes);
            const pathKind = new Uint8Array(kinds.length);
            for (let i = 0; i < kinds.length; i++) if (PATH_KINDS.has(kinds[i])) pathKind[i] = 1;

            let rIdx = 0;
            let curRootU = rootU.length > 0 ? rootU[0] : 0;
            let curQPath = rootPathId.length > 0 ? q(interner.get(rootPathId[0]) || "") : "";
            let nextRootU = rootU.length > 1 ? rootU[1] : nNodes;

            for (let r = 0; r < rootU.length; r++) {
                out.row("rel_AST@File@Ast", rootFileNo[r] + "," + nodeId[rootU[r]]);
            }

            for (let u = 0; u < nNodes; u++) {
                while (u >= nextRootU && rIdx + 1 < rootU.length) {
                    rIdx++;
                    curRootU = rootU[rIdx];
                    curQPath = q(interner.get(rootPathId[rIdx]) || "");
                    nextRootU = rIdx + 1 < rootU.length ? rootU[rIdx + 1] : nNodes;
                }
                const p = parentCol[u];
                let sibIdx = 0;
                if (p !== 0xFFFFFFFF) {
                    sibIdx = childCount[p]++;
                    out.row("rel_CHILD@Ast@Ast", nodeId[p] + "," + nodeId[u]);
                }
                const ki = kindCol[u];
                const fl = flags[u];
                let lbl = "Ast;" + kinds[ki];
                if (fl & FLAG_STMT) lbl += ";Stmt";
                if (fl & FLAG_LOOP) lbl += ";Loop";
                if (fl & FLAG_INNER) lbl += ";Inner";
                const fid = fidCol[u];
                const pre = u - curRootU + 1;
                const post = endCol[u] - curRootU;
                const nid = nameId[u];
                const nm = nid >= 0 ? q(interner.get(nid) || "") : "";
                const oi = opId[u];
                const op = oi > 0 ? q(ops[oi]) : "";
                out.row("node_Ast",
                    nodeId[u] + "," + lbl + "," + (fid > 0 ? fid : "") + "," + pre + "," + post + "," +
                    depthCol[u] + "," + roles[roleCol[u]] + "," + sibIdx + "," + lineCol[u] + ",0," +
                    nm + "," + op + "," + (pathKind[ki] ? curQPath : "")
                );
            }
        }

        for (let i = 0; i < ch.nExits; i++) {
            out.row("node_Exit", ch.exitId[i] + ",Exit," + ch.exitFid[i]);
        }
        for (let i = 0; i < ch.bodySym.length; i++) {
            out.row("rel_BODY@Symbol@Ast", ch.bodySym[i] + "," + ch.bodyAst[i]);
        }
        for (let i = 0; i < ch.entryAstSym.length; i++) {
            out.row("rel_ENTRY@Symbol@Ast", ch.entryAstSym[i] + "," + ch.entryAstId[i]);
        }
        for (let i = 0; i < ch.entryExitSym.length; i++) {
            out.row("rel_ENTRY@Symbol@Exit", ch.entryExitSym[i] + "," + ch.entryExitId[i]);
        }

        if (auxGraph) {
            const csr = auxGraph.exportCSR();
            const offsets = csr.offsets, edges = csr.edges, types = csr.types;
            const nV = offsets.length - 1;
            for (let u = 0; u < nV; u++) {
                const start = offsets[u], end = offsets[u + 1];
                if (start === end) continue;
                const uId = nodeId[u];
                let argIdx = 0;
                for (let ei = start; ei < end; ei++) {
                    const v = edges[ei];
                    const t = types ? types[ei] : 0;
                    if (t === EDGE_LBODY) out.row("rel_LBODY@Ast@Ast", uId + "," + nodeId[v]);
                    else if (t === EDGE_LCOND) out.row("rel_LCOND@Ast@Ast", uId + "," + nodeId[v]);
                    else if (t === EDGE_ARG) out.row("rel_ARG@Ast@Ast", uId + "," + nodeId[v] + "," + (argIdx++));
                    else if (t === EDGE_DOES) out.row("rel_DOES@Ast@Ast", uId + "," + nodeId[v]);
                    else if (t === EDGE_REFERS_R || t === EDGE_REFERS_W || t === EDGE_REFERS_A) {
                        out.row("rel_REFERS@Ast@Ast", uId + "," + nodeId[v] + "," + EDGE_TO_RW[t]);
                    } else if (t >= EDGE_FLOW && t <= EDGE_FLOW_DEFAULT) {
                        out.row("rel_FLOW@Ast@Ast", uId + "," + nodeId[v] + "," + EDGE_TO_WHEN[t]);
                    } else if (t >= EDGE_FLOW_EXIT && t <= EDGE_FLOW_EXIT_DEFAULT) {
                        out.row("rel_FLOW@Ast@Exit", uId + "," + ch.exitId[v - nNodes] + "," + EDGE_TO_WHEN[t]);
                    }
                }
            }
        }
    }

    // Export unified symbol & linker tables
    const tMod = readBin(storeDir + "/t_Module.bin");
    for (let i = 0; i < tMod.id.length; i++) {
        out.row("node_Module", tMod.id[i] + ",Module," + tMod.cgid[i] + "," + q(tMod.name[i]) + "," + tMod.nFiles[i] + "," + tMod.nSymbols[i]);
    }
    const tFile = readBin(storeDir + "/t_File.bin");
    for (let i = 0; i < tFile.id.length; i++) {
        out.row("node_File", tFile.id[i] + ",File," + q(tFile.path[i]) + "," + q(tFile.module[i]) + "," + tFile.lang[i] + "," + q(tFile.ext[i]) + "," + tFile.lines[i] + "," + tFile.isTest[i] + "," + tFile.isGenerated[i]);
        out.row("rel_CONTAINS@Module@File", tFile.modNodeId[i] + "," + tFile.id[i]);
    }
    const tSym = readBin(storeDir + "/t_Symbol.bin");
    for (let i = 0; i < tSym.id.length; i++) {
        out.row("node_Symbol",
            tSym.id[i] + ",Symbol," + tSym.ID[i] + "," + q(tSym.Name[i]) + "," + tSym.Kind[i] + "," +
            tSym.FileID[i] + "," + tSym.ModuleID[i] + "," + tSym.LineStart[i] + "," + tSym.LineEnd[i] + "," +
            tSym.Sloc[i] + "," + tSym.IsStatic[i] + "," + tSym.IsInline[i] + "," + tSym.IsPublic[i] + "," +
            tSym.IsTest[i] + "," + tSym.IsEntrypoint[i] + "," + tSym.IsGenerated[i] + "," + tSym.IsVariadic[i] + "," +
            tSym.NParams[i] + "," + tSym.Cyclomatic[i] + "," + tSym.NBranches[i] + "," + tSym.NLoops[i] + "," +
            tSym.NSwitch[i] + "," + tSym.NGotos[i] + "," + tSym.NLabels[i] + "," + tSym.NReturns[i] + "," +
            tSym.RetNull[i] + "," + tSym.RetNeg[i] + "," + tSym.RetZero[i] + "," + tSym.NErrno[i] + "," +
            tSym.NCalls[i] + "," + tSym.NFnptrCalls[i] + "," + tSym.NRestrict[i] + "," + tSym.NVariadicFmt[i] + "," +
            tSym.NEpoll[i] + "," + tSym.NUring[i] + "," + tSym.NKqueue[i] + "," + tSym.NLockAcquire[i] + "," +
            tSym.NLockRelease[i] + "," + tSym.NMemcpy[i] + "," + tSym.NLocals[i] + "," +
            qOpt(tSym.ReturnType[i]) + "," + qOpt(tSym.Signature[i]) + "," +
            tSym.FanIn[i] + "," + tSym.FanOut[i] + "," + tSym.IsRecursive[i] + "," +
            tSym.NUnresolvedCalls[i] + "," + tSym.NExternalCalls[i] + "," + tSym.NMacroCalls[i] + "," +
            tSym.NGlobalWrite[i] + "," + tSym.NMemory[i] + "," + tSym.NIO[i] + "," + tSym.NStdio[i] + "," +
            tSym.NExec[i] + "," + tSym.NLibm[i] + "," + tSym.NInteger[i] + "," + tSym.NConcurrency[i] + "," +
            tSym.NReentrancy[i] + "," + tSym.NAlloc[i] + "," + tSym.NFree[i] + "," +
            q(tSym.path[i]) + "," + q(tSym.module[i])
        );
        out.row("rel_DEFINES@File@Symbol", tSym.FileID[i] + "," + tSym.id[i]);
    }
    const tGlobal = readBin(storeDir + "/t_Global.bin");
    for (let i = 0; i < tGlobal.id.length; i++) {
        out.row("node_Global", tGlobal.id[i] + ",Global," + tGlobal.FileID[i] + "," + q(tGlobal.Name[i]) + "," + tGlobal.Line[i] + "," + tGlobal.IsStatic[i] + "," + tGlobal.IsExtern[i] + "," + tGlobal.IsConst[i] + "," + tGlobal.IsVolatile[i] + "," + tGlobal.IsAtomic[i] + "," + tGlobal.IsArray[i] + "," + tGlobal.PtrDepth[i] + "," + tGlobal.HasInit[i] + "," + tGlobal.ModuleID[i]);
        out.row("rel_HAS@File@Global", tGlobal.FileID[i] + "," + tGlobal.id[i]);
    }
    const tDecl = readBin(storeDir + "/t_Decl.bin");
    for (let i = 0; i < tDecl.id.length; i++) {
        out.row("node_Decl", tDecl.id[i] + ",Decl," + tDecl.FileID[i] + "," + q(tDecl.Name[i]) + "," + tDecl.Line[i]);
        out.row("rel_HAS@File@Decl", tDecl.FileID[i] + "," + tDecl.id[i]);
    }
    const tImport = readBin(storeDir + "/t_Import.bin");
    for (let i = 0; i < tImport.id.length; i++) {
        out.row("node_Import", tImport.id[i] + ",Import," + tImport.FileID[i] + "," + q(tImport.Target[i]) + "," + tImport.Kind[i] + "," + tImport.Line[i] + "," + tImport.IsRelative[i] + "," + tImport.IsExternal[i] + "," + tImport.HasTargetID[i] + "," + tImport.TargetID[i]);
        out.row("rel_HAS@File@Import", tImport.FileID[i] + "," + tImport.id[i]);
    }
    const tHazard = readBin(storeDir + "/t_Hazard.bin");
    for (let i = 0; i < tHazard.id.length; i++) {
        out.row("node_Hazard", tHazard.id[i] + ",Hazard," + tHazard.SymbolID[i] + "," + q(tHazard.Pattern[i]) + "," + tHazard.Category[i] + "," + tHazard.N[i]);
        out.row("rel_HAS@Symbol@Hazard", tHazard.SymbolID[i] + "," + tHazard.id[i]);
    }
    const tAddr = readBin(storeDir + "/t_AddrTaken.bin");
    for (let i = 0; i < tAddr.id.length; i++) {
        out.row("node_AddrTaken", tAddr.id[i] + ",AddrTaken," + q(tAddr.Name[i]) + "," + tAddr.Line[i] + "," + tAddr.Kind[i] + "," + tAddr.SymbolID[i] + "," + tAddr.HasSym[i] + "," + tAddr.FileID[i]);
        if (tAddr.HasSym[i] === "true") out.row("rel_HAS@Symbol@AddrTaken", tAddr.SymbolID[i] + "," + tAddr.id[i]);
    }
    const tCalls = readBin(storeDir + "/t_Calls.bin");
    for (let i = 0; i < tCalls.s.length; i++) {
        out.row("rel_CALLS@Symbol@Symbol", tCalls.s[i] + "," + tCalls.t[i] + "," + tCalls.n[i] + "," + tCalls.ns[i] + "," + tCalls.sameFile[i] + "," + tCalls.sameModule[i]);
    }
    const tInc = readBin(storeDir + "/t_Includes.bin");
    for (let i = 0; i < tInc.s.length; i++) {
        out.row("rel_INCLUDES@File@File", tInc.s[i] + "," + tInc.t[i] + "," + tInc.line[i]);
    }
    const tTgt = readBin(storeDir + "/t_Target.bin");
    for (let i = 0; i < tTgt.astId.length; i++) {
        out.row("rel_TARGET@Ast@Symbol", tTgt.astId[i] + "," + tTgt.symId[i]);
    }
    const tLocal = readBin(storeDir + "/t_Local.bin");
    for (let i = 0; i < tLocal.id.length; i++) {
        out.row("node_Local", tLocal.id[i] + ",Local," + tLocal.SymbolID[i] + "," + tLocal.Line[i] + "," + q(tLocal.Name[i]) + "," + tLocal.IsConst[i] + "," + tLocal.HasInit[i] + "," + tLocal.Ordinal[i]);
        out.row("rel_HAS@Symbol@Local", tLocal.SymbolID[i] + "," + tLocal.id[i]);
    }
    const tParam = readBin(storeDir + "/t_Param.bin");
    for (let i = 0; i < tParam.id.length; i++) {
        out.row("node_Param", tParam.id[i] + ",Param," + tParam.SymbolID[i] + "," + tParam.Pos[i] + "," + qOpt(tParam.Name[i]) + "," + tParam.HasName[i] + "," + qOpt(tParam.Type[i]) + "," + tParam.IsVariadic[i] + "," + tParam.IsRef[i]);
        out.row("rel_HAS@Symbol@Param", tParam.SymbolID[i] + "," + tParam.id[i]);
    }
    const tMemop = readBin(storeDir + "/t_Memop.bin");
    for (let i = 0; i < tMemop.id.length; i++) {
        out.row("node_Memop", tMemop.id[i] + ",Memop," + tMemop.SymbolID[i] + "," + tMemop.FileID[i] + "," + q(tMemop.Fn[i]) + "," + q(tMemop.Dst[i]) + "," + q(tMemop.Src[i]) + "," + q(tMemop.SizeArg[i]) + "," + q(tMemop.SizeBuf[i]) + "," + q(tMemop.DstTail[i]) + "," + tMemop.Line[i]);
        out.row("rel_HAS@Symbol@Memop", tMemop.SymbolID[i] + "," + tMemop.id[i]);
    }
    const tAlloc = readBin(storeDir + "/t_Alloc.bin");
    for (let i = 0; i < tAlloc.id.length; i++) {
        out.row("node_Alloc", tAlloc.id[i] + ",Alloc," + tAlloc.SymbolID[i] + "," + tAlloc.FileID[i] + "," + q(tAlloc.Fn[i]) + "," + q(tAlloc.SizeExpr[i]) + "," + tAlloc.Line[i]);
        out.row("rel_HAS@Symbol@Alloc", tAlloc.SymbolID[i] + "," + tAlloc.id[i]);
    }
    const tLock = readBin(storeDir + "/t_Lock.bin");
    for (let i = 0; i < tLock.id.length; i++) {
        out.row("node_Lock", tLock.id[i] + ",Lock," + tLock.SymbolID[i] + "," + tLock.FileID[i] + "," + q(tLock.Name[i]) + "," + tLock.Line[i]);
        out.row("rel_HAS@Symbol@Lock", tLock.SymbolID[i] + "," + tLock.id[i]);
    }
    const tApi = readBin(storeDir + "/t_ApiUse.bin");
    for (let i = 0; i < tApi.id.length; i++) {
        out.row("node_ApiUse", tApi.id[i] + ",ApiUse," + tApi.SymbolID[i] + "," + tApi.FileID[i] + "," + q(tApi.NS[i]) + "," + q(tApi.Fn[i]) + "," + tApi.Line[i]);
        out.row("rel_HAS@Symbol@ApiUse", tApi.SymbolID[i] + "," + tApi.id[i]);
    }
    const tSec = readBin(storeDir + "/t_Secret.bin");
    for (let i = 0; i < tSec.id.length; i++) {
        out.row("node_Secret", tSec.id[i] + ",Secret," + tSec.SymbolID[i] + "," + tSec.HasSym[i] + "," + tSec.FileID[i] + "," + q(tSec.Value[i]) + "," + tSec.Line[i]);
        out.row("rel_HAS@Symbol@Secret", tSec.SymbolID[i] + "," + tSec.id[i]);
    }
    const tCfg = readBin(storeDir + "/t_Cfg.bin");
    for (let i = 0; i < tCfg.id.length; i++) {
        out.row("node_Cfg", tCfg.id[i] + ",Cfg," + tCfg.FileID[i] + "," + q(tCfg.Directive[i]) + "," + q(tCfg.Expr[i]) + "," + tCfg.Line[i] + "," + tCfg.IsConfig[i]);
        out.row("rel_HAS@File@Cfg", tCfg.FileID[i] + "," + tCfg.id[i]);
    }

    out.closeAll(true);
    ok = true;
    } finally {
        if (!ok) out.closeAll(false);
    }

    const keys = Array.from(counts.keys()).sort();
    let body = "";
    for (let i = 0; i < keys.length; i++) {
        const tbl = keys[i];
        const sz = file.stat(outDir + "/" + tbl + ".csv").size;
        body += tbl + ".csv\t" + sz + "\n";
    }
    const tmp = outDir + "/cg.manifest.tmp";
    file.writeFile(tmp, body);
    file.rename(tmp, outDir + "/cg.manifest");
    return counts;
}
