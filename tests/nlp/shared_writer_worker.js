Worker.parent.onmessage = (e) => {
    const text = new Uint8Array(e.data.bytes), ids = new Uint32Array(e.data.ids), f = new Int32Array(e.data.flag);
    Atomics.store(f, 0, 1);
    let v = 0;
    while (Atomics.load(f, 0) !== 2) {
        v ^= 1;
        text[text.length - 1] = v ? 0xf0 : 97;
        ids.fill(v ? 256 : 97);
    }
    Worker.parent.onmessage = null;
};
