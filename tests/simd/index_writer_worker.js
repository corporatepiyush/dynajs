Worker.parent.onmessage = (e) => {
    const idx = new Int32Array(e.data.idx), flag = new Int32Array(e.data.flag);
    Atomics.store(flag, 0, 1);
    while (Atomics.load(flag, 0) !== 2) {
        for (let i = 0; i < idx.length; i += 7) idx[i] = 0x7fff0000;
        for (let i = 0; i < idx.length; i += 7) idx[i] = 0;
    }
    Worker.parent.onmessage = null;
};
