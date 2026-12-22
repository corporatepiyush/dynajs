// Shared by the node generator and the engine replay: runs one generated program and renders its log, result or throw.

const AsyncFunction = (async () => {}).constructor;

export async function runProgram(src) {
    const log = [];
    const str = (v) => {
        if (typeof v === "string") return JSON.stringify(v);
        if (typeof v === "bigint") return v + "n";
        if (typeof v === "symbol") return v.toString();
        if (typeof v === "function") return "fn";
        if (Object.is(v, -0)) return "-0";
        if (v === null || typeof v !== "object") return String(v);
        if (v instanceof Error) return v.constructor.name + (v instanceof AggregateError ? "[" + v.errors.map(str) + "]" : "");
        if (Array.isArray(v)) return "[" + Array.from(v, str).join(",") + "]";
        return "{" + Reflect.ownKeys(v).map((k) => String(k) + ":" + ("value" in Object.getOwnPropertyDescriptor(v, k) ? str(v[k]) : "accessor")).join(",") + "}";
    };
    const out = (...xs) => { if (log.length < 300) log.push(xs.map(str).join(" ")); };
    let end;
    try {
        end = "ok " + str(await new AsyncFunction("log", src)(out));
    } catch (e) {
        end = "throw " + (e instanceof Error ? e.constructor.name : str(e));
    }
    for (let i = 0; i < 60; i++) await null;
    return log.join("; ") + " => " + end;
}
