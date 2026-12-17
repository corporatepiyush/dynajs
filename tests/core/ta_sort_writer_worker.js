Worker.parent.onmessage = (e) => {
    const words = new Uint32Array(e.data.words), flag = new Int32Array(e.data.flag);
    Atomics.store(flag, 0, 1);
    let x = 0x9e3779b9;
    while (Atomics.load(flag, 0) !== 2) {
        for (let i = 0; i < words.length; i++) {
            x ^= x << 13;
            x >>>= 0;
            x ^= x >>> 17;
            x ^= x << 5;
            x >>>= 0;
            words[i] = x & 1 ? 0 : x;
        }
    }
    Worker.parent.onmessage = null;
};
