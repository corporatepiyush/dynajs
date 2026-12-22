// Shared dual-mode (memory / disk) harness for dyna:docdb tests.
// Usage:
//   DOCDB_TEST_MODE=memory ./dynajs <test.js>   (in-memory anonymous mmap)
//   DOCDB_TEST_MODE=disk   ./dynajs <test.js>   (disk-backed partitioned mmap)
//   ./dynajs <test.js>                          (runs BOTH modes sequentially)
import * as fs from "dyna:file";
import * as sys from "dyna:sys";
import * as rawDocdb from "dyna:docdb";

const { Path } = fs;

function isPlainObj(v) {
    return v !== null && typeof v === "object" && !Array.isArray(v) && !(v instanceof Path)
        && !ArrayBuffer.isView(v) && !(v instanceof ArrayBuffer);
}

export function getModes() {
    const m = sys.getEnv("DOCDB_TEST_MODE");
    if (m === "memory" || m === "disk")
        return [m];
    return ["memory", "disk"];
}

export function docdbTmpPath(dir, name) {
    return new Path(dir + "/" + name);
}

export function docdbForMode(mode, dir) {
    if (mode === "memory")
        return { mod: rawDocdb, cleanup: () => {} };
    let seq = 0;
    const dbs = [];
    const subDir = dir ? null : fs.makeTempDir("dyna-docdb-disk-");
    const baseDir = dir || subDir;
    const nextPath = () => new Path(baseDir + "/db_" + (++seq));

    class DiskDatabase extends rawDocdb.Database {
        constructor(...args) {
            const out = args.slice();
            if (out.length === 0) {
                out.push(undefined, { path: nextPath() });
            } else if (out.length === 1) {
                out.push({ path: nextPath() });
            } else if (out[1] === undefined) {
                out[1] = { path: nextPath() };
            } else if (isPlainObj(out[1])) {
                const pd = Object.getOwnPropertyDescriptor(out[1], "path");
                const rd = Object.getOwnPropertyDescriptor(out[1], "readOnly");
                if (!pd && !(rd && "value" in rd && rd.value === true)) {
                    const desc = Object.getOwnPropertyDescriptors(out[1]);
                    desc.path = { value: nextPath(), writable: true, enumerable: true, configurable: true };
                    out[1] = Object.create(Object.getPrototypeOf(out[1]), desc);
                }
            }
            super(...out);
            dbs.push(this);
        }
    }

    const mod = Object.assign({}, rawDocdb, { Database: DiskDatabase });
    const cleanup = () => {
        for (const d of dbs) {
            try { if (!d.closed) d.close(); } catch (_) {}
        }
        if (subDir) {
            try { fs.removeAll(subDir); } catch (_) {}
        }
    };
    return { mod, cleanup };
}

export async function runDualMode(fn) {
    for (const mode of getModes()) {
        const { mod, cleanup } = docdbForMode(mode);
        try {
            await fn(mode, mod);
        } finally {
            cleanup();
        }
    }
}
