// Shared dual-mode (memory / disk) harness for all tests/mmapds/*.js suites.
// Usage:
//   MMAPDS_TEST_MODE=memory ./dynajs tests/mmapds/test_mmapds_*.js   (pure in-memory)
//   MMAPDS_TEST_MODE=disk   ./dynajs tests/mmapds/test_mmapds_*.js   (all instances disk-backed)
//   ./dynajs tests/mmapds/test_mmapds_*.js                           (runs BOTH modes sequentially)
import * as fs from "dyna:file";
import * as sys from "dyna:sys";

const { Path } = fs;

function isPlainObj(v) {
    return v !== null && typeof v === "object" && !Array.isArray(v) && !(v instanceof Path)
        && !ArrayBuffer.isView(v) && !(v instanceof ArrayBuffer);
}

// Per-class options argument specification:
// kind "opt0": constructor(opts?)
// kind "req1": constructor(arg0, opts?)
// kind "optnum0": constructor(numOrOpts?, opts?) -- BitSet, UnionFind, HyperLogLog, RStarTree, TDigest
// kind "req1_opt2": constructor(arg0, optArg1?, opts?) -- BloomFilter, CountMinSketch, SegTree
// kind "req2": constructor(arg0, arg1, opts?) -- CSRGraph
// kind "kd": constructor(points, dimsOrOpts?, opts?) -- KDTree
const CLASS_SPEC = {
    BTree: "opt0",
    RangeSet: "opt0",
    RoaringBitmap: "opt0",
    Interner: "opt0",
    Trie: "opt0",
    PatriciaTrie: "opt0",
    XArray: "opt0",
    InvertedIndex: "opt0",
    Graph: "opt0",
    Multiset: "opt0",
    Multimap: "opt0",
    BiMap: "opt0",
    Table: "opt0",
    ConsistentHash: "opt0",
    Deque: "opt0",
    List: "opt0",
    Heap: "opt0",
    MinMaxHeap: "opt0",
    IndexedHeap: "opt0",
    SortedSet: "opt0",
    SortedMap: "opt0",
    RBTree: "opt0",
    WBTree: "opt0",
    SkipList: "opt0",
    OrderedMap: "opt0",
    RangeMap: "opt0",
    IntervalTree: "opt0",
    ZSet: "opt0",
    CuckooFilter: "req1",
    Fenwick: "req1",
    BKDTree: "req1",
    SuffixArray: "req1",
    LRU: "req1",
    TopK: "req1",
    RingBuffer: "req1",
    SyntaxTree: "req1",
    BitSet: "optnum0",
    HyperLogLog: "hll",
    UnionFind: "optnum0",
    RStarTree: "optnum0",
    TDigest: "optnum0",
    BloomFilter: "req1_opt2",
    CountMinSketch: "req1_opt2",
    SegTree: "req1_opt2",
    CSRGraph: "req2",
    KDTree: "kd",
};

function transformOpts(opt, mode, nextPath) {
    if (mode === "memory") {
        if (!isPlainObj(opt)) return opt;
        const pd = Object.getOwnPropertyDescriptor(opt, "path");
        // Only strip valid Path instances; keep invalid/hostile path tests untouched!
        if (!pd || !("value" in pd) || !(pd.value instanceof Path)) return opt;
        const desc = Object.getOwnPropertyDescriptors(opt);
        delete desc.path;
        return Object.defineProperties({}, desc);
    }
    // disk mode
    if (opt === undefined) {
        return { path: nextPath() };
    }
    if (!isPlainObj(opt)) return opt;
    const pd = Object.getOwnPropertyDescriptor(opt, "path");
    if (pd) return opt;
    const rd = Object.getOwnPropertyDescriptor(opt, "readOnly");
    // Preserve { readOnly: true } without path so negative readOnly tests still throw
    if (rd && "value" in rd && rd.value === true) return opt;
    const desc = Object.getOwnPropertyDescriptors(opt);
    desc.path = { value: nextPath(), writable: true, enumerable: true, configurable: true };
    return Object.defineProperties({}, desc);
}

function rewriteArgs(spec, args, mode, nextPath) {
    const out = args.slice();
    if (spec === "opt0") {
        if (out.length === 0) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        out[0] = transformOpts(out[0], mode, nextPath);
        return out;
    }
    if (spec === "req1") {
        if (out.length < 1) return out;
        if (out.length === 1) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        out[1] = transformOpts(out[1], mode, nextPath);
        return out;
    }
    if (spec === "req2") {
        if (out.length < 2) return out;
        if (out.length === 2) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        out[2] = transformOpts(out[2], mode, nextPath);
        return out;
    }
    if (spec === "hll") {
        if (out.length === 0) {
            if (mode === "disk") out.push(undefined, { path: nextPath() });
            return out;
        }
        if (out.length === 1) {
            if (typeof out[0] === "number" || out[0] === undefined) {
                if (mode === "disk") out.push({ path: nextPath() });
            }
            return out;
        }
        out[1] = transformOpts(out[1], mode, nextPath);
        return out;
    }
    if (spec === "optnum0") {
        if (out.length === 0) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        if (out.length === 1) {
            if (isPlainObj(out[0])) {
                out[0] = transformOpts(out[0], mode, nextPath);
            } else if (typeof out[0] === "number" || out[0] === undefined) {
                if (mode === "disk") out.push({ path: nextPath() });
            }
            return out;
        }
        out[1] = transformOpts(out[1], mode, nextPath);
        return out;
    }
    if (spec === "req1_opt2") {
        if (out.length < 1) return out;
        if (out.length === 1) {
            if (mode === "disk") {
                out.push(undefined, { path: nextPath() });
            }
            return out;
        }
        if (out.length === 2) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        out[2] = transformOpts(out[2], mode, nextPath);
        return out;
    }
    if (spec === "kd") {
        if (out.length < 1) return out;
        if (out.length === 1) {
            if (mode === "disk") out.push({ path: nextPath() });
            return out;
        }
        if (out.length === 2) {
            if (isPlainObj(out[1])) {
                out[1] = transformOpts(out[1], mode, nextPath);
            } else if (typeof out[1] === "number" || out[1] === undefined) {
                if (mode === "disk") out.push({ path: nextPath() });
            }
            return out;
        }
        out[2] = transformOpts(out[2], mode, nextPath);
        return out;
    }
    return out;
}

function wrapClassClean(Cls, name, mode, nextPath) {
    const spec = CLASS_SPEC[name];
    if (!spec) return Cls;
    let proxy;
    proxy = new Proxy(Cls, {
        construct(target, args, newTarget) {
            const adj = rewriteArgs(spec, args, mode, nextPath);
            return Reflect.construct(target, adj, newTarget === proxy ? target : newTarget);
        },
        get(target, prop) {
            if (prop === "from" && (name === "Fenwick" || name === "SegTree")) {
                return function (...args) {
                    const fspec = name === "Fenwick" ? "req1" : "req1_opt2";
                    const adj = rewriteArgs(fspec, args, mode, nextPath);
                    return target.from(...adj);
                };
            }
            if (prop === "fromParents" && name === "SyntaxTree") {
                return function (...args) {
                    const adj = rewriteArgs("req1", args, mode, nextPath);
                    return target.fromParents(...adj);
                };
            }
            return Reflect.get(target, prop, target);
        },
    });
    return proxy;
}

async function drainPipe(pipe) {
    const parts = [];
    for await (const c of pipe) parts.push(c);
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    parts.reduce((o, p) => (out.set(p, o), o + p.length), 0);
    return new TextDecoder().decode(out);
}

export function mdsTmpPath(prefix) {
    const base = (sys.getEnv("TMPDIR") || ".agent-work/tmp").replace(/\/+$/, "");
    fs.makeDir(new Path(base), { recursive: true });
    return `${base}/${prefix}_${Date.now()}_${Math.floor(Math.random() * 1e9)}`;
}

// Call at top of each test_mmapds_*.js suite.
// If MMAPDS_TEST_MODE is unset or "both", re-executes this script separately in "memory" and "disk" modes.
export async function initMmapdsMode(rawMmapds, tag) {
    const raw = (sys.getEnv("MMAPDS_TEST_MODE") || "both").toLowerCase();
    if (raw === "both") {
        const exe = sys.args()[0];
        const script = scriptArgs[0];
        for (const m of ["memory", "disk"]) {
            print(`>>> [${tag}] mode=${m}`);
            const p = new sys.Spawn(exe, [script], {
                stdin: "ignore",
                stdout: "pipe",
                stderr: "pipe",
                env: { MMAPDS_TEST_MODE: m },
                extendEnv: true,
            });
            const [out, err] = await Promise.all([drainPipe(p.stdout), drainPipe(p.stderr)]);
            const r = await p.wait();
            p.close();
            if (out) print(out.trimEnd());
            if (err) print(err.trimEnd());
            if (r.code !== 0 || r.signal !== null) {
                throw new Error(`${tag} failed in mode=${m} (code=${r.code}, signal=${r.signal})`);
            }
        }
        sys.exit(0);
    }
    if (raw !== "memory" && raw !== "disk") {
        throw new Error(`invalid MMAPDS_TEST_MODE="${raw}" (expected memory, disk, or both)`);
    }
    const mode = raw;
    const autoDir = mdsTmpPath(`mds_mode_${tag}_${mode}`);
    if (mode === "disk") {
        fs.makeDir(new Path(autoDir), { recursive: true });
    }
    let seq = 0;
    const nextPath = (clsName) => new Path(`${autoDir}/${clsName}_${seq++}`);

    const wrapped = {};
    for (const key of Object.keys(rawMmapds)) {
        const val = rawMmapds[key];
        if (typeof val === "function" && CLASS_SPEC[key]) {
            wrapped[key] = wrapClassClean(val, key, mode, () => nextPath(key));
        } else {
            wrapped[key] = val;
        }
    }

    const cleanup = () => {
        if (mode === "disk") {
            try { fs.removeAll(new Path(autoDir)); } catch (_) {}
        }
    };
    return { mmapds: wrapped, mode, isDisk: mode === "disk", isMemory: mode === "memory", cleanup };
}
