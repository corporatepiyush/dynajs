const writers = new WeakMap();

export async function pipeRead(stream, buf) {
    const r = stream.getReader({ mode: "byob" });
    try {
        const { value, done } = await r.read(new Uint8Array(buf.length));
        if (done) return 0;
        buf.set(value);
        return value.length;
    } finally { r.releaseLock(); }
}

export function pipeWriter(child) {
    let w = writers.get(child);
    if (!w) writers.set(child, w = child.stdin.getWriter());
    return w;
}
