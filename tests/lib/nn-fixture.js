// tests/lib/nn-fixture.js -- random BERT weights and a .safetensors writer for the dyna:nn suites (test_nn_bert.js, sigfuzz baselines).
let seed = 777;
export const reseed = (s) => { seed = s; };
export const rnd = (lo = -1, hi = 1) => lo + ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32) * (hi - lo);
export const vec = (n, lo, hi) => Float32Array.from({ length: n }, () => rnd(lo, hi));
export const TINY_CONFIG = { hidden_size: 16, num_hidden_layers: 2, num_attention_heads: 2, intermediate_size: 32, vocab_size: 30, max_position_embeddings: 20, type_vocab_size: 2, layer_norm_eps: 1e-12, hidden_act: "gelu" };
export function makeWeights(cfg, { gamma = false } = {}) {
    const H = cfg.hidden_size, I = cfg.intermediate_size, W = {};
    const lnw = gamma ? "gamma" : "weight", lnb = gamma ? "beta" : "bias";
    W["embeddings.word_embeddings.weight"] = { shape: [cfg.vocab_size, H], data: vec(cfg.vocab_size * H, -0.5, 0.5) };
    W["embeddings.position_embeddings.weight"] = { shape: [cfg.max_position_embeddings, H], data: vec(cfg.max_position_embeddings * H, -0.5, 0.5) };
    W["embeddings.token_type_embeddings.weight"] = { shape: [cfg.type_vocab_size, H], data: vec(cfg.type_vocab_size * H, -0.5, 0.5) };
    W["embeddings.LayerNorm." + lnw] = { shape: [H], data: vec(H, 0.8, 1.2) };
    W["embeddings.LayerNorm." + lnb] = { shape: [H], data: vec(H, -0.1, 0.1) };
    for (let l = 0; l < cfg.num_hidden_layers; l++) {
        const p = "encoder.layer." + l + ".";
        for (const [n, r, c] of [["attention.self.query", H, H], ["attention.self.key", H, H], ["attention.self.value", H, H], ["attention.output.dense", H, H], ["intermediate.dense", I, H], ["output.dense", H, I]]) {
            W[p + n + ".weight"] = { shape: [r, c], data: vec(r * c, -0.25, 0.25) };
            W[p + n + ".bias"] = { shape: [r], data: vec(r, -0.2, 0.2) };
        }
        for (const n of ["attention.output.LayerNorm", "output.LayerNorm"]) {
            W[p + n + "." + lnw] = { shape: [H], data: vec(H, 0.8, 1.2) };
            W[p + n + "." + lnb] = { shape: [H], data: vec(H, -0.1, 0.1) };
        }
    }
    return W;
}
export function safetensorsBytes(tensors, metadata, pad = 0) {
    const names = Object.keys(tensors), hdr = {};
    if (metadata) hdr.__metadata__ = metadata;
    let off = 0;
    const dts = { F32: 4, F16: 2, BF16: 2, I8: 1, I64: 8 };
    for (const n of names) {
        const x = tensors[n], dt = x.dtype || "F32", bytes = x.bytes || new Uint8Array(x.data.buffer, x.data.byteOffset, x.data.byteLength);
        x.raw = bytes;
        hdr[n] = { dtype: dt, shape: x.shape, data_offsets: [off, off + bytes.length] };
        if (bytes.length !== dts[dt] * x.shape.reduce((p, q) => p * q, 1)) throw new Error("bad test tensor " + n);
        off += bytes.length;
    }
    let json = JSON.stringify(hdr);
    json += " ".repeat((8 - (json.length % 8)) % 8 + pad);
    const hb = new TextEncoder().encode(json), out = new Uint8Array(8 + hb.length + off);
    new DataView(out.buffer).setBigUint64(0, BigInt(hb.length), true);
    out.set(hb, 8);
    let at = 8 + hb.length;
    for (const n of names) {
        out.set(tensors[n].raw, at);
        at += tensors[n].raw.length;
    }
    return out;
}
