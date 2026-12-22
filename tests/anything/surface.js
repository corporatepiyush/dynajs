// The callable surface: every function of the globals and the pure modules; nothing that reaches files, processes or the network.

export const MODULES = ["args", "bytes", "compress", "config", "cron", "crypto", "csv", "dataframe", "decimal", "docdb", "encoding", "hash", "html", "json", "lexparse", "matcher", "mathx", "ml",
    "netip", "nlp", "nn", "oauth2", "otp", "protobuf", "random", "schema", "semver", "serialize", "simd", "sql", "svg", "time", "transformer", "unicode", "url", "uuid", "validate", "vec", "xml", "yaml", "fts", "mesh", "ts"];

const GLOBALS = ["Object", "Array", "String", "Number", "Boolean", "Symbol", "BigInt", "Math", "Date", "RegExp", "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "ArrayBuffer", "SharedArrayBuffer",
    "DataView", "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "BigInt64Array", "BigUint64Array", "Float16Array", "Float32Array", "Float64Array",
    "JSON", "Promise", "Reflect", "Proxy", "Atomics", "Iterator", "Error", "AggregateError", "DisposableStack", "parseInt", "parseFloat", "isNaN", "isFinite", "decodeURI", "decodeURIComponent",
    "encodeURI", "encodeURIComponent", "escape", "unescape", "atob", "btoa", "structuredClone", "TextEncoder", "TextDecoder", "URL", "URLSearchParams", "Blob", "Headers", "FormData", "AbortController"];

// names that wait, run code or reach outside the process
export const UNSAFE = /^(wait|waitAsync|sleep|run|runNow|start|listen|connect|serve|fetch|spawn|exec|exit|load|save|persist|open|openFile|readFile|writeFile|compile(Native)?File|fromFile|toFile|import|eval|CSVFile|Scheduler|readParquet|writeParquet|loadFile|saveFile|download)$|File$|Sync$|Path$/;

export async function namespace(module) {
    return module === "global" ? globalThis : await import("dyna:" + module);
}

export function resolve(ns, path) {
    return path.reduce((o, k) => (k === "@ta" ? Object.getPrototypeOf(Uint8Array) : k.startsWith("@@") ? o[Symbol[k.slice(2)]] : o[k]), ns);
}

/** [{ path, kind: "call" | "method" | "getter" }] for one module or the globals. */
export async function targets(module) {
    const ns = await namespace(module), out = [], seen = new Set();
    const names = (o) => Reflect.ownKeys(o).map((k) => (typeof k === "symbol" ? (Symbol[(k.description || "").slice(7)] === k ? "@@" + k.description.slice(7) : null) : k)).filter((k) => k !== null);
    const visit = (value, path, depth) => {
        if (value === null || (typeof value !== "object" && typeof value !== "function") || seen.has(value)) return;
        seen.add(value);
        if (typeof value === "function") out.push({ path, kind: "call" });
        for (const k of names(value)) {
            if (["length", "name", "prototype", "caller", "arguments", "constructor"].includes(k) || UNSAFE.test(k)) continue;
            const key = k.startsWith("@@") ? Symbol[k.slice(2)] : k, desc = Object.getOwnPropertyDescriptor(value, key);
            if (desc && typeof desc.value === "function") visit(desc.value, [...path, k], depth + 1);
            else if (desc && typeof desc.value === "object" && depth < 1) visit(desc.value, [...path, k], depth + 1);
        }
        const proto = typeof value === "function" ? value.prototype : undefined;
        if (proto && typeof proto === "object" && proto !== Object.prototype && !seen.has(proto)) {
            seen.add(proto);
            for (const k of names(proto)) {
                if (k === "constructor" || UNSAFE.test(k)) continue;
                const desc = Object.getOwnPropertyDescriptor(proto, k.startsWith("@@") ? Symbol[k.slice(2)] : k);
                if (typeof desc.value === "function") out.push({ path: [...path, "prototype", k], kind: "method" });
                else if (desc.get) out.push({ path: [...path, "prototype", k], kind: "getter" });
            }
        }
    };
    const roots = module === "global" ? GLOBALS : Object.keys(ns);
    for (const k of roots) if (!UNSAFE.test(k) && ns[k] !== undefined) visit(ns[k], [k], 0);
    if (module === "global") visit(Object.getPrototypeOf(Uint8Array), ["@ta"], 0);
    return out;
}
