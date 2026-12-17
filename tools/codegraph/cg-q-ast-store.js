// library: imported by tools/codegraph/cg-q-ast.js (direct SyntaxTree + Graph AST queries on the binary store)
import { RoaringBitmap } from "dyna:structures";
import { qs } from "./cg-lib.js";
import {
    EDGE_ARG, EDGE_DOES, EDGE_LBODY, EDGE_LCOND,
    FLAG_INNER, FLAG_LOOP, FLAG_STMT,
    MASK_FLOW_ALL, MASK_REFERS,
    findRootIndex, loadChunk, readBin,
} from "./cg-store.js";

const EMPTY_U32 = new Uint32Array(0);
const CLO_RE = /cloexec/i;
const POW2 = new Set(["1", "2", "4", "8", "16", "32", "64", "128", "256", "512", "1024", "4096"]);
const AUX_QUERIES = new Set([
    "A11", "A12", "alloc-churn", "alloc-in-loop", "format-in-loop", "lock-in-loop",
    "syscall-in-loop", "call-in-bound", "div-in-loop", "modulo-in-loop",
    "locale-number-parse", "lock-release-path", "qQ54",
]);

function prepareChunk(raw) {
    const tree = raw.tree;
    const kindMap = new Map();
    if (tree) {
        const kinds = tree.kinds;
        for (let i = 0; i < kinds.length; i++) kindMap.set(kinds[i], i);
    }
    const rootPaths = new Array(raw.rootPathId.length);
    for (let i = 0; i < raw.rootPathId.length; i++) {
        rootPaths[i] = raw.interner.get(raw.rootPathId[i]) || "";
    }
    const ch = {
        nNodes: raw.nNodes,
        nExits: raw.nExits,
        tree,
        auxGraph: raw.auxGraph,
        auxCSR: raw.auxGraph ? raw.auxGraph.exportCSR() : null,
        interner: raw.interner,
        nodeId: raw.nodeId,
        flags: raw.flags,
        nameId: raw.nameId,
        opId: raw.opId,
        ops: raw.ops,
        rootU: raw.rootU,
        rootPaths,
        kindMap,
        kindCol: tree ? tree.column("kind") : null,
        lineCol: tree ? tree.column("tok") : null,
        fidCol: tree ? tree.column("value") : null,
        kindId(name) {
            const id = kindMap.get(name);
            return id === undefined ? -1 : id;
        },
        ofKind(name) {
            if (!tree) return EMPTY_U32;
            const id = kindMap.get(name);
            return id === undefined ? EMPTY_U32 : tree.ofKind(id);
        },
        nameOf(u) {
            const id = raw.nameId[u];
            return id >= 0 ? (raw.interner.get(id) || "") : "";
        },
        opOf(u) {
            const oi = raw.opId[u];
            return oi > 0 ? raw.ops[oi] : "";
        },
        pathOf(u) {
            const ri = findRootIndex(raw.rootU, u);
            return ri >= 0 ? rootPaths[ri] : "";
        },
    };
    return ch;
}

export function ast_load_store(ctx, ids) {
    let needAux = false;
    for (let i = 0; i < ids.length; i++) {
        if (AUX_QUERIES.has(ids[i])) { needAux = true; break; }
    }
    const mf = readBin(ctx.storeDir + "/manifest.bin");
    const nch = mf.nch || 0;
    const chunks = [];
    for (let k = 1; k <= nch; k++) {
        chunks.push(prepareChunk(loadChunk(ctx.storeDir + "/c" + k, { aux: needAux })));
    }
    ctx.astStore = { chunks };
}

function emitSites(ctx, SITES) {
    for (const k of SITES) ctx.row(qs(k));
}

function collectCloFids(ch) {
    const clo = new RoaringBitmap();
    const idents = ch.ofKind("Ident");
    for (let i = 0; i < idents.length; i++) {
        const u = idents[i];
        const nm = ch.nameOf(u);
        if (nm.length >= 7 && (nm.indexOf("x") >= 0 || nm.indexOf("X") >= 0) && CLO_RE.test(nm)) {
            const fid = ch.fidCol[u];
            if (fid > 0) clo.add(fid);
        }
    }
    return clo;
}

function callSites(ctx, re) {
    const SITES = new Set();
    const R = new Map();
    const chunks = ctx.astStore.chunks;
    for (let ci = 0; ci < chunks.length; ci++) {
        const ch = chunks[ci];
        const calls = ch.ofKind("Call");
        for (let i = 0; i < calls.length; i++) {
            const u = calls[i];
            const p = ch.pathOf(u);
            if (!p.startsWith("src/")) continue;
            const nm = ch.nameOf(u);
            let hit = R.get(nm);
            if (hit === undefined) { hit = re.test(nm); R.set(nm, hit); }
            if (hit) SITES.add(p + ":" + ch.lineCol[u]);
        }
    }
    emitSites(ctx, SITES);
}

function loopCall(ctx, inner, re, re2) {
    const SITES = new Set();
    const R1 = new Map(), R2 = re2 ? new Map() : null;
    const chunks = ctx.astStore.chunks;
    const loopNames = ["For", "While", "Do"];
    for (let ci = 0; ci < chunks.length; ci++) {
        const ch = chunks[ci];
        if (!ch.tree || !ch.auxCSR) continue;
        const callK = ch.kindId("Call");
        if (callK < 0) continue;
        const { offsets, edges, types } = ch.auxCSR;
        for (let li = 0; li < 3; li++) {
            const loops = ch.ofKind(loopNames[li]);
            for (let i = 0; i < loops.length; i++) {
                const l = loops[i];
                if (inner && !(ch.flags[l] & FLAG_INNER)) continue;
                const lp = ch.pathOf(l);
                if (!lp.startsWith("src/")) continue;
                const start = offsets[l], end = offsets[l + 1];
                for (let ei = start; ei < end; ei++) {
                    if ((types ? types[ei] : 0) !== EDGE_LBODY) continue;
                    const b = edges[ei];
                    const bFid = ch.fidCol[b];
                    if (bFid === 0) continue;
                    const bCalls = ch.tree.ofKind(callK, b);
                    let h1 = false, h2 = !re2;
                    for (let j = 0; j < bCalls.length; j++) {
                        const c = bCalls[j];
                        if (ch.fidCol[c] !== bFid) continue;
                        const nm = ch.nameOf(c);
                        if (!h1) {
                            let m1 = R1.get(nm);
                            if (m1 === undefined) { m1 = re.test(nm); R1.set(nm, m1); }
                            if (m1) h1 = true;
                        }
                        if (!h2) {
                            let m2 = R2.get(nm);
                            if (m2 === undefined) { m2 = re2.test(nm); R2.set(nm, m2); }
                            if (m2) h2 = true;
                        }
                        if (h1 && h2) { SITES.add(lp + ":" + ch.lineCol[l]); break; }
                    }
                }
            }
        }
    }
    emitSites(ctx, SITES);
}

function arithLoop(ctx, isDiv) {
    const SITES = new Set();
    const chunks = ctx.astStore.chunks;
    const loopNames = ["For", "While", "Do"];
    for (let ci = 0; ci < chunks.length; ci++) {
        const ch = chunks[ci];
        if (!ch.tree || !ch.auxCSR) continue;
        const binK = ch.kindId("Binary"), asgK = ch.kindId("Assign");
        if (binK < 0 && asgK < 0) continue;
        const identK = ch.kindId("Ident"), memK = ch.kindId("Member");
        const numK = ch.kindId("NumLit"), sztK = ch.kindId("SizeofT");
        const { offsets, edges, types } = ch.auxCSR;
        const checkNodes = (nodes, bFid) => {
            for (let j = 0; j < nodes.length; j++) {
                const d = nodes[j];
                if (ch.fidCol[d] !== bFid) continue;
                const op = ch.opOf(d);
                if (isDiv) {
                    if (op !== "/" && op !== "/=") continue;
                } else {
                    if (op !== "%" && op !== "%=") continue;
                }
                const kids = ch.tree.children(d);
                if (kids.length < 2) continue;
                const k1 = kids[1];
                const kk = ch.kindCol[k1];
                if (isDiv) {
                    if ((kk === identK || kk === memK) && !/^[A-Z][A-Z0-9_]+$/.test(ch.nameOf(k1))) return true;
                } else {
                    if (!(kk === numK && POW2.has(ch.nameOf(k1))) && kk !== sztK) return true;
                }
            }
            return false;
        };
        for (let li = 0; li < 3; li++) {
            const loops = ch.ofKind(loopNames[li]);
            for (let i = 0; i < loops.length; i++) {
                const l = loops[i];
                if (isDiv && !(ch.flags[l] & FLAG_INNER)) continue;
                const lp = ch.pathOf(l);
                if (!lp.startsWith("src/")) continue;
                const start = offsets[l], end = offsets[l + 1];
                for (let ei = start; ei < end; ei++) {
                    if ((types ? types[ei] : 0) !== EDGE_LBODY) continue;
                    const b = edges[ei];
                    const bFid = ch.fidCol[b];
                    if (bFid === 0) continue;
                    const hit = (binK >= 0 && checkNodes(ch.tree.ofKind(binK, b), bFid)) ||
                        (asgK >= 0 && checkNodes(ch.tree.ofKind(asgK, b), bFid));
                    if (hit) SITES.add(lp + ":" + ch.lineCol[l]);
                }
            }
        }
    }
    emitSites(ctx, SITES);
}

function reachesExit(ch, a, REL) {
    const { offsets, edges, types } = ch.auxCSR;
    const nNodes = ch.nNodes;
    const Q = [a];
    const SEEN = new RoaringBitmap();
    for (let head = 0; head < Q.length; head++) {
        const x = Q[head];
        const start = offsets[x], end = offsets[x + 1];
        for (let ei = start; ei < end; ei++) {
            const t = types ? types[ei] : 0;
            if (((1 << t) & MASK_FLOW_ALL) === 0) continue;
            const y = edges[ei];
            if (y >= nNodes) return true;
            if (REL.has(y)) continue;
            if (!SEEN.has(y)) { SEEN.add(y); Q.push(y); }
        }
    }
    return false;
}

export const STORE_QUERIES = {
    "A01"(ctx) { callSites(ctx, /^(?:alloca|__builtin_alloca)$/); },
    "A13"(ctx) { callSites(ctx, /^(?:localtime|gmtime|ctime|asctime|getpwnam|getpwuid|getgrnam|getgrgid|gethostbyname|gethostbyaddr|inet_ntoa|ttyname|getlogin)$/); },
    "sort-call"(ctx) { callSites(ctx, /^[A-Za-z0-9_]*qsort[A-Za-z0-9_]*$/); },

    "A11"(ctx) {
        const SITES = new Set();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree || !ch.auxCSR) continue;
            const cloFids = collectCloFids(ch);
            const calls = ch.ofKind("Call");
            const { offsets, edges, types } = ch.auxCSR;
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const nm = ch.nameOf(c);
                if (nm !== "open" && nm !== "openat") continue;
                const p = ch.pathOf(c);
                if (!p.startsWith("src/")) continue;
                let any = false, clo = false;
                const start = offsets[c], end = offsets[c + 1];
                for (let ei = start; ei < end; ei++) {
                    if ((types ? types[ei] : 0) !== EDGE_ARG) continue;
                    const arg = edges[ei];
                    const aEnd = ch.tree.end(arg);
                    for (let v = arg; v < aEnd; v++) {
                        const vn = ch.nameOf(v);
                        if (vn.startsWith("O_")) any = true;
                        if (vn === "O_CLOEXEC") clo = true;
                    }
                }
                const fid = ch.fidCol[c];
                if (any && !clo && (fid === 0 || !cloFids.has(fid))) SITES.add(p + ":" + ch.lineCol[c]);
            }
        }
        emitSites(ctx, SITES);
    },

    "A12"(ctx) {
        const SITES = new Set();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree) continue;
            const cloFids = collectCloFids(ch);
            const calls = ch.ofKind("Call");
            const csr = ch.auxCSR;
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const nm = ch.nameOf(c);
                if (nm !== "socket" && nm !== "accept" && nm !== "pipe" && nm !== "socketpair") continue;
                const p = ch.pathOf(c);
                if (!p.startsWith("src/") || p.startsWith("src/fuzz/")) continue;
                let bound = false;
                if (csr) {
                    const kids = ch.tree.children(c);
                    if (kids.length > 0) {
                        const k0 = kids[0];
                        const start = csr.offsets[k0], end = csr.offsets[k0 + 1];
                        for (let ei = start; ei < end; ei++) {
                            const t = csr.types ? csr.types[ei] : 0;
                            if (((1 << t) & MASK_REFERS) !== 0) { bound = true; break; }
                        }
                    }
                }
                const fid = ch.fidCol[c];
                if (!bound && (fid === 0 || !cloFids.has(fid))) SITES.add(p + ":" + ch.lineCol[c]);
            }
        }
        emitSites(ctx, SITES);
    },

    "alloc-churn"(ctx) { loopCall(ctx, false, /^[A-Za-z0-9_]*(?:malloc|calloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*$/, /^[A-Za-z0-9_]*free[A-Za-z0-9_]*$/); },
    "alloc-in-loop"(ctx) { loopCall(ctx, true, /^[A-Za-z0-9_]*(?:malloc|calloc|realloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*$/, null); },
    "format-in-loop"(ctx) { loopCall(ctx, false, /^[A-Za-z0-9_]*printf$/, null); },
    "lock-in-loop"(ctx) { loopCall(ctx, false, /^(?:[A-Za-z0-9_]*mutex_lock|[A-Za-z0-9_]*rwlock_[A-Za-z0-9_]*lock|[A-Za-z0-9_]*spin_lock|[A-Za-z0-9_]*Lock[A-Za-z0-9_]*Mutex|[A-Za-z0-9_]+_lock|atomic_fetch_[A-Za-z0-9_]+|atomic_exchange[A-Za-z0-9_]*|atomic_compare_exchange[A-Za-z0-9_]*|__atomic_fetch_[A-Za-z0-9_]+|__atomic_[A-Za-z0-9_]*exchange[A-Za-z0-9_]*|__sync_[A-Za-z0-9_]+|__c11_atomic_(?:fetch|exchange|compare)[A-Za-z0-9_]*)$/, null); },
    "syscall-in-loop"(ctx) { loopCall(ctx, false, /^(?:read|write|pread|pwrite|readv|writev|send|recv|sendto|recvfrom|sendmsg|recvmsg|sendmmsg|clock_gettime|gettimeofday|time|getpid|gettid|stat|fstat|lstat|lseek|fsync|fdatasync|fcntl|ioctl|epoll_ctl|kevent|poll|select|open|openat|close|access|mmap|munmap|mprotect|getrusage|sched_yield|nanosleep|usleep|getenv|sysconf|mach_absolute_time)$/, null); },

    "call-in-bound"(ctx) {
        const SITES = new Set();
        const chunks = ctx.astStore.chunks;
        const loopNames = ["For", "While", "Do"];
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree || !ch.auxCSR) continue;
            const callK = ch.kindId("Call");
            if (callK < 0) continue;
            const { offsets, edges, types } = ch.auxCSR;
            for (let li = 0; li < 3; li++) {
                const loops = ch.ofKind(loopNames[li]);
                for (let i = 0; i < loops.length; i++) {
                    const l = loops[i];
                    const lp = ch.pathOf(l);
                    if (!lp.startsWith("src/")) continue;
                    const start = offsets[l], end = offsets[l + 1];
                    for (let ei = start; ei < end; ei++) {
                        if ((types ? types[ei] : 0) !== EDGE_LCOND) continue;
                        const cond = edges[ei];
                        const cFid = ch.fidCol[cond];
                        if (cFid === 0) continue;
                        const cCalls = ch.tree.ofKind(callK, cond);
                        for (let j = 0; j < cCalls.length; j++) {
                            const c = cCalls[j];
                            if (ch.fidCol[c] !== cFid) continue;
                            const nm = ch.nameOf(c);
                            if (nm !== "" && !/^[A-Z][A-Z0-9_]+$/.test(nm) && nm !== "likely" && nm !== "unlikely") {
                                SITES.add(lp + ":" + ch.lineCol[l]);
                                break;
                            }
                        }
                    }
                }
            }
        }
        emitSites(ctx, SITES);
    },

    "div-in-loop"(ctx) { arithLoop(ctx, true); },
    "modulo-in-loop"(ctx) { arithLoop(ctx, false); },

    "goto-loop"(ctx) {
        const SITES = new Set();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            const gotos = ch.ofKind("Goto");
            if (gotos.length === 0) continue;
            const labels = ch.ofKind("Label");
            if (labels.length === 0) continue;
            const LMAP = new Map();
            for (let i = 0; i < labels.length; i++) {
                const u = labels[i];
                if (!(ch.flags[u] & FLAG_STMT)) continue;
                const fid = ch.fidCol[u];
                const nm = ch.nameOf(u);
                if (fid > 0 && nm !== "") {
                    const k = fid + "\0" + nm;
                    let arr = LMAP.get(k);
                    if (!arr) { arr = []; LMAP.set(k, arr); }
                    arr.push(u);
                }
            }
            for (let i = 0; i < gotos.length; i++) {
                const g = gotos[i];
                if (!(ch.flags[g] & FLAG_STMT)) continue;
                const gp = ch.pathOf(g);
                const fid = ch.fidCol[g], nm = ch.nameOf(g);
                if (!gp.startsWith("src/") || fid === 0 || nm === "") continue;
                const list = LMAP.get(fid + "\0" + nm);
                if (!list) continue;
                for (let j = 0; j < list.length; j++) {
                    const t = list[j];
                    if (t < g) SITES.add(gp + ":" + ch.lineCol[t]);
                }
            }
        }
        emitSites(ctx, SITES);
    },

    "mM22"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const FD_FID = new Map();
        const NGOTO = new Map();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            const fds = ch.ofKind("FuncDef");
            for (let i = 0; i < fds.length; i++) {
                const u = fds[i];
                FD_FID.set(ch.nodeId[u], ch.fidCol[u]);
            }
            const gotos = ch.ofKind("Goto");
            for (let i = 0; i < gotos.length; i++) {
                const g = gotos[i];
                if (!(ch.flags[g] & FLAG_STMT)) continue;
                const fid = ch.fidCol[g];
                if (fid > 0) NGOTO.set(fid, (NGOTO.get(fid) || 0) + 1);
            }
        }
        const sName = S.cols.Name, sNGotos = S.cols.NGotos;
        for (const [s, bodies] of ctx.BODY) {
            for (let i = 0; i < bodies.length; i++) {
                const f = Number(bodies[i]);
                if (FD_FID.has(f) && Number(sNGotos.get(s)) > 3) {
                    ctx.r2(qs(sName.get(s)), NGOTO.get(FD_FID.get(f)) || 0);
                }
            }
        }
    },

    "fsync-without-fullfsync"(ctx) {
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            const calls = ch.ofKind("Call");
            if (calls.length === 0) continue;
            const N = new Map();
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const nm = ch.nameOf(c);
                if (nm === "fsync" || nm === "fdatasync") {
                    const fid = ch.fidCol[c];
                    if (fid > 0) N.set(fid, (N.get(fid) || 0) + 1);
                }
            }
            if (N.size === 0) continue;
            const FULL = new RoaringBitmap();
            const idents = ch.ofKind("Ident");
            for (let i = 0; i < idents.length; i++) {
                const u = idents[i];
                if (ch.nameOf(u) === "F_FULLFSYNC") {
                    const fid = ch.fidCol[u];
                    if (fid > 0) FULL.add(fid);
                }
            }
            const fds = ch.ofKind("FuncDef");
            for (let i = 0; i < fds.length; i++) {
                const f = fds[i];
                const fid = ch.fidCol[f];
                const cnt = N.get(fid);
                if (cnt && !FULL.has(fid)) ctx.r2(qs(ch.nameOf(f)), cnt);
            }
        }
    },

    "locale-number-parse"(ctx) {
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            const calls = ch.ofKind("Call");
            if (calls.length === 0) continue;
            const strK = ch.kindId("StrLit");
            const csr = ch.auxCSR;
            const N = new Map();
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const fid = ch.fidCol[c];
                if (fid === 0) continue;
                const nm = ch.nameOf(c);
                let hit = nm === "strtod" || nm === "strtof" || nm === "strtold" || nm === "atof";
                if (!hit && csr && strK >= 0 && nm.endsWith("scanf") && /^v?f?s?scanf$/.test(nm)) {
                    const start = csr.offsets[c], end = csr.offsets[c + 1];
                    for (let ei = start; ei < end; ei++) {
                        if ((csr.types ? csr.types[ei] : 0) !== EDGE_ARG) continue;
                        const arg = csr.edges[ei];
                        if (ch.kindCol[arg] === strK && /%[0-9*]*l?L?[fFeEgGaA]/.test(ch.nameOf(arg))) {
                            hit = true;
                            break;
                        }
                    }
                }
                if (hit) N.set(fid, (N.get(fid) || 0) + 1);
            }
            if (N.size === 0) continue;
            const fds = ch.ofKind("FuncDef");
            for (let i = 0; i < fds.length; i++) {
                const f = fds[i];
                const cnt = N.get(ch.fidCol[f]);
                if (cnt) ctx.r2(qs(ch.nameOf(f)), cnt);
            }
        }
    },

    "lock-release-path"(ctx) {
        const OUT = new Set();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree || !ch.auxCSR) continue;
            const calls = ch.ofKind("Call");
            const LOCKC_ACQ = new RoaringBitmap();
            const LOCKC_REL = new RoaringBitmap();
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const nm = ch.nameOf(c);
                if (nm === "pthread_mutex_lock" || nm === "dyn_mutex_lock") LOCKC_ACQ.add(c);
                else if (nm === "pthread_mutex_unlock" || nm === "dyn_mutex_unlock") LOCKC_REL.add(c);
            }
            if (LOCKC_ACQ.size === 0) continue;
            const ACQ = new RoaringBitmap();
            const REL = new RoaringBitmap();
            const { offsets, edges, types } = ch.auxCSR;
            const nV = ch.nNodes;
            for (let u = 0; u < nV; u++) {
                const start = offsets[u], end = offsets[u + 1];
                for (let ei = start; ei < end; ei++) {
                    if ((types ? types[ei] : 0) !== EDGE_DOES) continue;
                    const target = edges[ei];
                    if (LOCKC_ACQ.has(target)) ACQ.add(u);
                    else if (LOCKC_REL.has(target)) REL.add(u);
                }
            }
            if (ACQ.size === 0) continue;
            const FD = new Map();
            const fds = ch.ofKind("FuncDef");
            for (let i = 0; i < fds.length; i++) {
                const f = fds[i];
                const fid = ch.fidCol[f];
                if (fid > 0) {
                    let arr = FD.get(fid);
                    if (!arr) { arr = []; FD.set(fid, arr); }
                    arr.push(f);
                }
            }
            for (const a of ACQ) {
                const fid = ch.fidCol[a];
                const list = FD.get(fid);
                if (!fid || !list || !reachesExit(ch, a, REL)) continue;
                const line = ch.lineCol[a];
                for (let i = 0; i < list.length; i++) {
                    const f = list[i];
                    OUT.add("[" + qs(ch.nameOf(f)) + ", " + qs(ch.pathOf(f)) + ", " + line + "]");
                }
            }
        }
        for (const k of OUT) ctx.row(k);
    },

    "pointer-chase"(ctx) {
        const SITES = new Set();
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree) continue;
            const loopKinds = [];
            for (const ln of ["For", "While", "Do"]) {
                const k = ch.kindId(ln);
                if (k >= 0) loopKinds.push(k);
            }
            if (loopKinds.length === 0) continue;
            const tree = ch.tree;
            const identK = ch.kindId("Ident");
            const memK = ch.kindId("Member");
            const idxK = ch.kindId("Index");
            const ptrDeclK = ch.kindId("PointerDeclarator");
            const ternK = ch.kindId("Ternary");

            const hopChild = (x, idx) => {
                const kids = tree.children(x);
                return idx < kids.length ? kids[idx] : -1;
            };
            const hopArrowOf = (x, name) => {
                if (x < 0 || ch.kindCol[x] !== memK || ch.opOf(x) !== "->") return false;
                const y = hopChild(x, 0);
                return y >= 0 && ch.kindCol[y] === identK && ch.nameOf(y) === name;
            };
            const hopIndexOf = (x, name) => {
                if (x >= 0 && ch.kindCol[x] === memK && ch.opOf(x) === ".") x = hopChild(x, 0);
                if (x < 0 || ch.kindCol[x] !== idxK) return false;
                const y = hopChild(x, 1);
                return y >= 0 && ch.kindCol[y] === identK && ch.nameOf(y) === name;
            };
            const hopName = (x) => {
                const k = ch.kindCol[x];
                if (k === identK) return ch.nameOf(x);
                if (k !== ptrDeclK) return "";
                const kids = tree.children(x);
                for (let i = 0; i < kids.length; i++) {
                    if (ch.kindCol[kids[i]] === identK) return ch.nameOf(kids[i]);
                }
                return "";
            };
            const addLoopSites = (u, fid) => {
                let p = tree.parent(u);
                while (p >= 0) {
                    if ((ch.flags[p] & FLAG_LOOP) && ch.fidCol[p] === fid) {
                        const lp = ch.pathOf(p);
                        if (lp.startsWith("src/")) SITES.add(lp + ":" + ch.lineCol[p]);
                    }
                    p = tree.parent(p);
                }
            };

            const STEP = new Map();
            const BACK = new Map();
            const processCandidate = (a) => {
                const fid = ch.fidCol[a];
                if (fid === 0) return;
                const anc = tree.nearestAncestorAny(a, loopKinds);
                if (anc < 0 || ch.fidCol[anc] !== fid) return;
                const kids = tree.children(a);
                if (kids.length < 2) return;
                const lhs = kids[0], rhs = kids[kids.length - 1];
                const name = hopName(lhs);
                if (name === "") return;
                let hit = hopArrowOf(rhs, name) || hopIndexOf(rhs, name);
                const rk = ch.kindCol[rhs];
                if (!hit && (rk === idxK || rk === ptrDeclK || rk === ternK)) {
                    const rkids = tree.children(rhs);
                    for (let i = 0; i < rkids.length; i++) if (hopArrowOf(rkids[i], name)) hit = true;
                }
                if (hit) addLoopSites(a, fid);
                if (rk === memK && ch.opOf(rhs) === "->") {
                    const y = hopChild(rhs, 0);
                    if (y >= 0 && ch.kindCol[y] === identK && ch.nameOf(y) !== name) {
                        STEP.set(fid + "\0" + name, ch.nameOf(y));
                    }
                }
                if (rk === identK) {
                    BACK.set(fid + "\0" + name + "\0" + ch.nameOf(rhs), a);
                }
            };

            const asgs = ch.ofKind("Assign");
            const inits = ch.ofKind("InitDeclarator");
            let ai = 0, ii = 0;
            while (ai < asgs.length || ii < inits.length) {
                if (ii >= inits.length || (ai < asgs.length && asgs[ai] < inits[ii])) {
                    const a = asgs[ai++];
                    if (ch.opOf(a) === "=") processCandidate(a);
                } else {
                    processCandidate(inits[ii++]);
                }
            }

            for (const [key, a] of BACK) {
                const T = key.split("\0");
                if (STEP.get(T[0] + "\0" + T[2]) === T[1]) addLoopSites(a, Number(T[0]));
            }
        }
        emitSites(ctx, SITES);
    },

    "qQ54"(ctx) {
        const chunks = ctx.astStore.chunks;
        for (let ci = 0; ci < chunks.length; ci++) {
            const ch = chunks[ci];
            if (!ch.tree || !ch.auxCSR) continue;
            const asgK = ch.kindId("Assign"), identK = ch.kindId("Ident");
            if (asgK < 0 || identK < 0) continue;
            const calls = ch.ofKind("Call");
            if (calls.length === 0) continue;
            const { offsets, edges, types } = ch.auxCSR;
            const FD = new Map();
            const fds = ch.ofKind("FuncDef");
            for (let i = 0; i < fds.length; i++) {
                const f = fds[i];
                const fid = ch.fidCol[f];
                if (fid > 0) {
                    let arr = FD.get(fid);
                    if (!arr) { arr = []; FD.set(fid, arr); }
                    arr.push(f);
                }
            }
            const N = new Map();
            for (let i = 0; i < calls.length; i++) {
                const c = calls[i];
                const nm = ch.nameOf(c);
                if (nm.indexOf("realloc") < 0 || !/^[A-Za-z0-9_]*realloc[A-Za-z0-9_]*$/.test(nm)) continue;
                const a = ch.tree.parent(c);
                if (a < 0 || ch.kindCol[a] !== asgK) continue;
                const aKids = ch.tree.children(a);
                if (aKids.length < 2 || aKids[1] !== c) continue;
                const x = aKids[0];
                if (ch.kindCol[x] !== identK) continue;
                const aFid = ch.fidCol[a];
                const fdList = FD.get(aFid);
                if (!fdList) continue;
                // Find first ARG of c (index 0)
                let arg0 = -1;
                const cStart = offsets[c], cEnd = offsets[c + 1];
                for (let ei = cStart; ei < cEnd; ei++) {
                    if ((types ? types[ei] : 0) === EDGE_ARG) { arg0 = edges[ei]; break; }
                }
                if (arg0 < 0 || ch.kindCol[arg0] !== identK) continue;
                // Compare REFERS targets of x and arg0
                const xStart = offsets[x], xEnd = offsets[x + 1];
                const yStart = offsets[arg0], yEnd = offsets[arg0 + 1];
                for (let xi = xStart; xi < xEnd; xi++) {
                    if (((1 << (types ? types[xi] : 0)) & MASK_REFERS) === 0) continue;
                    const dx = edges[xi];
                    for (let yi = yStart; yi < yEnd; yi++) {
                        if (((1 << (types ? types[yi] : 0)) & MASK_REFERS) === 0) continue;
                        if (dx === edges[yi]) {
                            for (let fi = 0; fi < fdList.length; fi++) {
                                N.set(fdList[fi], (N.get(fdList[fi]) || 0) + 1);
                            }
                        }
                    }
                }
            }
            for (const [f, cnt] of N) ctx.r2(qs(ch.nameOf(f)), cnt);
        }
    },
};
