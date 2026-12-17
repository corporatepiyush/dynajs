// library: imported by tools/codegraph/cg-ast.js, cg-link.js, cg-graph.js, cg-lib.js, cg-q-ast.js, cg-export-csv.js
import * as file from "dyna:file";
import { Graph } from "dyna:graph";
import { MsgPackDecode, MsgPackEncode } from "dyna:serialize";
import { Interner, SyntaxTree } from "dyna:structures";

export const FLAG_STMT = 1;
export const FLAG_LOOP = 2;
export const FLAG_INNER = 4;

export const EDGE_LBODY = 0;
export const EDGE_LCOND = 1;
export const EDGE_ARG = 2;
export const EDGE_DOES = 3;
export const EDGE_REFERS_R = 4;
export const EDGE_REFERS_W = 5;
export const EDGE_REFERS_A = 6;
export const EDGE_FLOW = 7;
export const EDGE_FLOW_TRUE = 8;
export const EDGE_FLOW_FALSE = 9;
export const EDGE_FLOW_CASE = 10;
export const EDGE_FLOW_DEFAULT = 11;
export const EDGE_FLOW_EXIT = 12;
export const EDGE_FLOW_EXIT_TRUE = 13;
export const EDGE_FLOW_EXIT_FALSE = 14;
export const EDGE_FLOW_EXIT_CASE = 15;
export const EDGE_FLOW_EXIT_DEFAULT = 16;

export const MASK_LBODY = 1 << EDGE_LBODY;
export const MASK_LCOND = 1 << EDGE_LCOND;
export const MASK_ARG = 1 << EDGE_ARG;
export const MASK_DOES = 1 << EDGE_DOES;
export const MASK_REFERS = (1 << EDGE_REFERS_R) | (1 << EDGE_REFERS_W) | (1 << EDGE_REFERS_A);
export const MASK_FLOW_AST = (1 << EDGE_FLOW) | (1 << EDGE_FLOW_TRUE) | (1 << EDGE_FLOW_FALSE) | (1 << EDGE_FLOW_CASE) | (1 << EDGE_FLOW_DEFAULT);
export const MASK_FLOW_EXIT = (1 << EDGE_FLOW_EXIT) | (1 << EDGE_FLOW_EXIT_TRUE) | (1 << EDGE_FLOW_EXIT_FALSE) | (1 << EDGE_FLOW_EXIT_CASE) | (1 << EDGE_FLOW_EXIT_DEFAULT);
export const MASK_FLOW_ALL = MASK_FLOW_AST | MASK_FLOW_EXIT;

export const FLOW_WHEN_TO_AST = {
    "": EDGE_FLOW,
    "true": EDGE_FLOW_TRUE,
    "false": EDGE_FLOW_FALSE,
    "case": EDGE_FLOW_CASE,
    "default": EDGE_FLOW_DEFAULT,
};
export const FLOW_WHEN_TO_EXIT = {
    "": EDGE_FLOW_EXIT,
    "true": EDGE_FLOW_EXIT_TRUE,
    "false": EDGE_FLOW_EXIT_FALSE,
    "case": EDGE_FLOW_EXIT_CASE,
    "default": EDGE_FLOW_EXIT_DEFAULT,
};
export const EDGE_TO_WHEN = {
    [EDGE_FLOW]: "",
    [EDGE_FLOW_TRUE]: "true",
    [EDGE_FLOW_FALSE]: "false",
    [EDGE_FLOW_CASE]: "case",
    [EDGE_FLOW_DEFAULT]: "default",
    [EDGE_FLOW_EXIT]: "",
    [EDGE_FLOW_EXIT_TRUE]: "true",
    [EDGE_FLOW_EXIT_FALSE]: "false",
    [EDGE_FLOW_EXIT_CASE]: "case",
    [EDGE_FLOW_EXIT_DEFAULT]: "default",
};
export const EDGE_TO_RW = {
    [EDGE_REFERS_R]: "r",
    [EDGE_REFERS_W]: "w",
    [EDGE_REFERS_A]: "a",
};

export function packTyped(ta) {
    return new Uint8Array(ta.buffer, ta.byteOffset, ta.byteLength);
}

export function unpackTyped(bytes, Ctor) {
    if (!bytes || bytes.byteLength === 0) return new Ctor(0);
    const copy = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
    return new Ctor(copy);
}

export function writeBin(path, obj) {
    file.writeFile(path, MsgPackEncode(obj));
}

export function readBin(path) {
    return MsgPackDecode(file.readBytes(path));
}

export function saveChunk(dir, chunk) {
    file.makeDir(dir, { recursive: true });
    const hasTree = chunk.nNodes > 0;
    if (hasTree) {
        chunk.tree.save(new file.Path(dir + "/tree.st"), { fsync: false });
    }
    const hasAux = chunk.auxGraph !== null;
    if (hasAux) {
        chunk.auxGraph.save(new file.Path(dir + "/aux.gr"), { fsync: false });
    }
    chunk.interner.save(new file.Path(dir + "/str.int"), { fsync: false });
    writeBin(dir + "/meta.bin", {
        nNodes: chunk.nNodes,
        nExits: chunk.nExits,
        hasTree,
        hasAux,
        nodeId: packTyped(chunk.nodeId),
        flags: packTyped(chunk.flags),
        nameId: packTyped(chunk.nameId),
        opId: packTyped(chunk.opId),
        ops: chunk.ops,
        rootU: packTyped(chunk.rootU),
        rootFileNo: packTyped(chunk.rootFileNo),
        rootPathId: packTyped(chunk.rootPathId),
        exitId: packTyped(chunk.exitId),
        exitFid: packTyped(chunk.exitFid),
        bodySym: packTyped(chunk.bodySym),
        bodyAst: packTyped(chunk.bodyAst),
        entryAstSym: packTyped(chunk.entryAstSym),
        entryAstId: packTyped(chunk.entryAstId),
        entryExitSym: packTyped(chunk.entryExitSym),
        entryExitId: packTyped(chunk.entryExitId),
    });
}

export function loadChunk(dir, opts) {
    const needAux = !opts || opts.aux !== false;
    const raw = readBin(dir + "/meta.bin");
    const tree = raw.hasTree ? SyntaxTree.load(new file.Path(dir + "/tree.st")) : null;
    const auxGraph = (needAux && raw.hasAux) ? Graph.load(new file.Path(dir + "/aux.gr")) : null;
    const interner = Interner.load(new file.Path(dir + "/str.int"));
    return {
        nNodes: raw.nNodes,
        nExits: raw.nExits,
        tree,
        auxGraph,
        interner,
        nodeId: unpackTyped(raw.nodeId, Uint32Array),
        flags: unpackTyped(raw.flags, Uint8Array),
        nameId: unpackTyped(raw.nameId, Int32Array),
        opId: unpackTyped(raw.opId, Uint16Array),
        ops: raw.ops || [""],
        rootU: unpackTyped(raw.rootU, Uint32Array),
        rootFileNo: unpackTyped(raw.rootFileNo, Uint32Array),
        rootPathId: unpackTyped(raw.rootPathId, Int32Array),
        exitId: unpackTyped(raw.exitId, Uint32Array),
        exitFid: unpackTyped(raw.exitFid, Uint32Array),
        bodySym: unpackTyped(raw.bodySym, Uint32Array),
        bodyAst: unpackTyped(raw.bodyAst, Uint32Array),
        entryAstSym: unpackTyped(raw.entryAstSym, Uint32Array),
        entryAstId: unpackTyped(raw.entryAstId, Uint32Array),
        entryExitSym: unpackTyped(raw.entryExitSym, Uint32Array),
        entryExitId: unpackTyped(raw.entryExitId, Uint32Array),
    };
}

export function findRootIndex(rootU, u) {
    let lo = 0, hi = rootU.length - 1;
    while (lo <= hi) {
        const mid = (lo + hi) >>> 1;
        if (rootU[mid] <= u) lo = mid + 1;
        else hi = mid - 1;
    }
    return hi;
}

export function hasStore(dir) {
    return file.exists(dir + "/store/manifest.bin");
}

export function writeStoreManifest(outDir, nch, countsObj) {
    const storeDir = outDir + "/store";
    const files = [];
    const stack = [storeDir];
    while (stack.length > 0) {
        const d = stack.pop();
        for (const e of file.readDir(d)) {
            if (d === storeDir && (e.name === "manifest.bin" || e.name === "manifest.bin.tmp")) continue;
            const p = d + "/" + e.name;
            if (e.isDir && !e.isSymlink) stack.push(p);
            else if (e.isFile) {
                const rel = p.slice(storeDir.length + 1);
                files.push([rel, file.stat(p).size]);
            }
        }
    }
    files.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
    const tmp = storeDir + "/manifest.bin.tmp";
    writeBin(tmp, { v: 1, nch, files, counts: countsObj || {} });
    file.rename(tmp, storeDir + "/manifest.bin");
}

export function checkStoreManifest(outDir, dieFn) {
    const storeDir = outDir + "/store";
    const mf = storeDir + "/manifest.bin";
    if (!file.exists(mf)) dieFn("no store/manifest.bin in " + outDir + ": the build stage did not finish there");
    let data;
    try { data = readBin(mf); } catch { dieFn("cannot read " + mf); }
    if (!data || data.v !== 1 || !Number.isInteger(data.nch) || data.nch < 1 || !Array.isArray(data.files) || data.files.length === 0) {
        dieFn("invalid " + mf);
    }
    for (let i = 0; i < data.files.length; i++) {
        const entry = data.files[i];
        if (!Array.isArray(entry) || entry.length !== 2 || typeof entry[0] !== "string" || typeof entry[1] !== "number") {
            dieFn("invalid entry in " + mf);
        }
        const [rel, wantSz] = entry;
        const p = storeDir + "/" + rel;
        let st;
        try { st = file.stat(p); } catch { dieFn("incomplete store in " + outDir + ": " + rel + " is missing"); }
        if (st.size !== wantSz) dieFn("incomplete store in " + outDir + ": " + rel + " has " + st.size + " bytes, the manifest says " + wantSz);
    }
    return data;
}
