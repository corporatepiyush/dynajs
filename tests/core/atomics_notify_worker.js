const parent = Worker.parent;
parent.onmessage = (e) => {
    const ia = new Int32Array(e.data.sab);
    parent.postMessage({ type: "waiting" });
    const r = Atomics.wait(ia, e.data.idx, 0, e.data.timeoutMs);
    parent.postMessage({ type: "result", id: e.data.id, r });
};
