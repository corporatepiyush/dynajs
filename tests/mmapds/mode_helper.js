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

// Pure JSON options contract: every class constructor and static builder takes a single options object.
const MDS_CLASSES = new Set([
    "BTree", "RangeSet", "RoaringBitmap", "Interner", "Trie", "PatriciaTrie",
    "XArray", "InvertedIndex", "Graph", "Multiset", "Multimap", "BiMap",
    "Table", "ConsistentHash", "Deque", "List", "Heap", "MinMaxHeap",
    "IndexedHeap", "SortedSet", "SortedMap", "RBTree", "WBTree", "SkipList",
    "OrderedMap", "RangeMap", "IntervalTree", "ZSet", "CuckooFilter", "Fenwick",
    "BKDTree", "SuffixArray", "LRU", "TopK", "RingBuffer", "SyntaxTree",
    "BitSet", "HyperLogLog", "UnionFind", "RStarTree", "TDigest",
    "BloomFilter", "CountMinSketch", "SegTree", "CSRGraph", "KDTree",
]);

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

function rewriteArgs(args, mode, nextPath) {
    if (args.length > 1) return args.slice();
    if (args.length === 0) {
        return mode === "disk" ? [{ path: nextPath() }] : [];
    }
    return [transformOpts(args[0], mode, nextPath)];
}

function wrapClassClean(Cls, name, mode, nextPath) {
    if (!MDS_CLASSES.has(name)) return Cls;
    let proxy;
    proxy = new Proxy(Cls, {
        construct(target, args, newTarget) {
            const adj = rewriteArgs(args, mode, nextPath);
            return Reflect.construct(target, adj, newTarget === proxy ? target : newTarget);
        },
        get(target, prop) {
            if (prop === "from" && (name === "Fenwick" || name === "SegTree")) {
                return function (...args) {
                    const adj = rewriteArgs(args, mode, nextPath);
                    return target.from(...adj);
                };
            }
            if (prop === "fromParents" && name === "SyntaxTree") {
                return function (...args) {
                    const adj = rewriteArgs(args, mode, nextPath);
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
        if (typeof val === "function" && MDS_CLASSES.has(key)) {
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
