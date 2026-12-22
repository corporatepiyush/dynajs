// Shared sequential & random access parametric test & benchmark kit (P1-P10)
// Reused across dyna:mmapds, dyna:kv, and dyna:docdb Wave 0..8 suites.
import * as F from "dyna:file";
import { SAN, sanScale } from "./parametric.js";

export { SAN, sanScale };

export const PAYLOAD_EDGE_SIZES = [
    0, 14, 15, 32, 33, 256, 512, 513, 1024, 8192, 65500, 65600,
];

export const PARTITION_SIZE_MATRIX = [65536, 262144, 1048576];
export const META_PARTITION_SIZE_MATRIX = [16384, 65536, 262144, 1048576];
export const SCALE_SWEEP = [0, 1, 2, 15, 16, 17, 127, 128, 255, 1024];

export function makeStorageRng(seed) {
    let s = (seed >>> 0) || 0x9e3779b9;
    const u32 = () => {
        s ^= s << 13; s >>>= 0;
        s ^= s >>> 17; s >>>= 0;
        s ^= s << 5; s >>>= 0;
        return s;
    };
    return {
        u32,
        int(n) { return n <= 1 ? 0 : (u32() % n); },
        range(lo, hi) { return lo + (u32() % (hi - lo + 1)); },
        float() { return u32() / 4294967296; },
        shuffle(arr) {
            for (let i = arr.length - 1; i > 0; i--) {
                const j = u32() % (i + 1);
                const tmp = arr[i];
                arr[i] = arr[j];
                arr[j] = tmp;
            }
            return arr;
        },
        perm(n) {
            const out = new Int32Array(n);
            for (let i = 0; i < n; i++) out[i] = i;
            for (let i = n - 1; i > 0; i--) {
                const j = u32() % (i + 1);
                const tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
            return out;
        },
    };
}

// Fast binary-search Zipfian sampler over [0 .. n-1] with skew alpha (default 0.99)
export function makeZipfSampler(n, alpha = 0.99, seed = 0x51a7c0de) {
    const rng = makeStorageRng(seed);
    const cdf = new Float64Array(n);
    let sum = 0;
    for (let i = 0; i < n; i++) {
        sum += 1.0 / Math.pow(i + 1, alpha);
        cdf[i] = sum;
    }
    const inv = sum > 0 ? 1.0 / sum : 1.0;
    for (let i = 0; i < n; i++) cdf[i] *= inv;
    return () => {
        const u = rng.float();
        let lo = 0;
        let hi = n - 1;
        while (lo < hi) {
            const mid = (lo + hi) >>> 1;
            if (cdf[mid] < u) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    };
}

export function makePayload(size, tag = "p") {
    if (size <= 0) return "";
    const head = `${tag}:`;
    if (head.length >= size) return head.slice(0, size);
    const bodyLen = size - head.length;
    const ch = String.fromCharCode(97 + (tag.charCodeAt(0) % 26));
    return head + ch.repeat(bodyLen);
}

export function makeBinaryPayload(size, seed = 1) {
    const out = new Uint8Array(size);
    let x = (seed >>> 0) || 1;
    for (let i = 0; i < size; i++) {
        x = (Math.imul(x, 1664525) + 1013904223) >>> 0;
        out[i] = (x >>> 24) & 0xff;
    }
    return out;
}

// P1: pure sequential ascending [0 .. n-1]
export function genSeqAsc(n) {
    const out = new Int32Array(n);
    for (let i = 0; i < n; i++) out[i] = i;
    return out;
}

// P2: pure sequential descending [n-1 .. 0]
export function genSeqDesc(n) {
    const out = new Int32Array(n);
    for (let i = 0; i < n; i++) out[i] = n - 1 - i;
    return out;
}

// P3: uniform random permutation of [0 .. n-1]
export function genRandPerm(n, seed = 0x1337beef) {
    return makeStorageRng(seed).perm(n);
}

// P4: Zipfian skewed hot-set operations
export function genZipfIndices(nKeys, nOps, alpha = 0.99, seed = 0x71f099) {
    const sample = makeZipfSampler(nKeys, alpha, seed);
    const out = new Int32Array(nOps);
    for (let i = 0; i < nOps; i++) out[i] = sample();
    return out;
}

// P6: point query stream for 100% hit, 50/50 hit-miss, or 100% miss
export function genHitMissQueries(nPresent, count, mix = "50/50", seed = 0x600d06) {
    const rng = makeStorageRng(seed);
    const keys = new Int32Array(count);
    const expectedHit = new Uint8Array(count);
    for (let i = 0; i < count; i++) {
        const wantHit = mix === "100-hit" ? true : (mix === "100-miss" ? false : (i & 1) === 0);
        if (wantHit) {
            keys[i] = rng.int(nPresent);
            expectedHit[i] = 1;
        } else {
            keys[i] = nPresent + 100000 + rng.int(nPresent + 1000);
            expectedHit[i] = 0;
        }
    }
    return { keys, expectedHit };
}

// P7: update plan exercising same-size, grow, shrink, and inline<->blob transitions
export function genUpdatePlan(nKeys, nOps, seed = 0x7777aa) {
    const rng = makeStorageRng(seed);
    const ops = [];
    const sizes = [0, 14, 15, 32, 33, 256, 512, 513, 2048, 8192];
    for (let i = 0; i < nOps; i++) {
        const key = rng.int(nKeys);
        const phase = i & 3;
        let size;
        if (phase === 0) size = 32;            // same-size inline
        else if (phase === 1) size = 8192;     // grow inline -> 8 KiB blob
        else if (phase === 2) size = 14;       // shrink 8 KiB blob -> inline edge
        else size = sizes[rng.int(sizes.length)];
        ops.push({ key, size, seq: i });
    }
    return ops;
}

// P9: YCSB mixed workload generator (profiles: "A" 50R/50W, "B" 95R/5W, "D" read-latest, "E" 95% range/5% ins)
export function genYcsbWorkload(profile, initialKeys, nOps, seed = 0x9999ee) {
    const rng = makeStorageRng(seed);
    const zipf = makeZipfSampler(Math.max(1, initialKeys), 0.99, seed ^ 0x55aa55aa);
    let nextKey = initialKeys;
    const ops = [];
    for (let i = 0; i < nOps; i++) {
        const r = rng.int(100);
        if (profile === "A") {
            const k = zipf();
            ops.push(r < 50 ? { op: "read", key: k } : { op: "write", key: k, seq: i });
        } else if (profile === "B") {
            const k = zipf();
            ops.push(r < 95 ? { op: "read", key: k } : { op: "write", key: k, seq: i });
        } else if (profile === "D") {
            if (r < 5) {
                ops.push({ op: "insert", key: nextKey++, seq: i });
            } else {
                const back = Math.min(nextKey - 1, zipf());
                ops.push({ op: "read", key: Math.max(0, nextKey - 1 - back) });
            }
        } else {
            // Profile E: 95% short range scan + 5% insert
            if (r < 5) {
                ops.push({ op: "insert", key: nextKey++, seq: i });
            } else {
                const lo = rng.int(Math.max(1, nextKey));
                const span = 1 + rng.int(32);
                ops.push({ op: "scan", lo, hi: lo + span, limit: 16 });
            }
        }
    }
    return ops;
}

// P10: adversarial shared-prefix keys with optional embedded NUL bytes
export function genSharedPrefixKeys(n, prefixLen = 512, withNul = true) {
    const base = "P".repeat(prefixLen);
    const keys = [];
    for (let i = 0; i < n; i++) {
        const mid = withNul ? `\0${(i & 7)}\0` : "_";
        keys.push(`${base}${mid}${String(i).padStart(6, "0")}`);
    }
    return keys;
}

// Clone a disk store directory cleanly for isolated corruption tests
export function cloneStoreDir(srcDir, dstDir) {
    F.makeDir(dstDir, { recursive: true });
    for (const ent of F.readDir(srcDir)) {
        if (!ent.isFile) continue;
        const bytes = F.readBytes(srcDir.join(ent.name));
        F.writeFile(dstDir.join(ent.name), bytes);
    }
    return dstDir;
}

// Inspect v2 meta.mds dual-slot A/B superblocks (Slot 0 at 0..4095, Slot 1 at 4096..8191; clean_gen @ +48)
export function readMetaABSlots(dir) {
    const buf = F.readBytes(dir.join("meta.mds"));
    const dv = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const gen0 = buf.length >= 4096 ? dv.getBigUint64(48, true) : 0n;
    const gen1 = buf.length >= 8192 ? dv.getBigUint64(4096 + 48, true) : 0n;
    const activeSlot = gen1 > gen0 ? 1 : 0;
    const staleSlot = activeSlot ^ 1;
    return { buf, gen0, gen1, activeSlot, staleSlot };
}

export function corruptMetaSlot(dir, slotIndex, byteOffset = 24, xorMask = 0xff) {
    const p = dir.join("meta.mds");
    const buf = F.readBytes(p);
    buf[slotIndex * 4096 + byteOffset] ^= xorMask;
    F.writeFile(p, buf);
}

export function corruptBothMetaSlots(dir, byteOffset = 24, xorMask = 0xff) {
    const p = dir.join("meta.mds");
    const buf = F.readBytes(p);
    buf[byteOffset] ^= xorMask;
    buf[4096 + byteOffset] ^= xorMask;
    F.writeFile(p, buf);
}

export function percentiles(sortedMs) {
    const n = sortedMs.length;
    if (n === 0) return { p50: 0, p99: 0, p999: 0 };
    const at = (q) => sortedMs[Math.min(n - 1, Math.floor(q * (n - 1)))];
    return { p50: at(0.5), p99: at(0.99), p999: at(0.999) };
}
