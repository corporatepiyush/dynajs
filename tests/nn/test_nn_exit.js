// timeout: 600
// solo: wall-time ratios between a cancelled and a completed run
// covers: c:src/modules/nn/nn-module.c c:src/modules/nn/nn-bert.c c:src/core/tensork/tensork-gemm.c -- a script that ends with an nn job in flight does not wait for the whole job
// ORACLE: each job runs in a child dynajs twice: awaited to the end, and left in flight while the script throws (or while --timeout-ms expires).
// The CLI then joins the compute thread at teardown, so without cancellation the second run costs as much as the first.
import { suite } from "../lib/kit.js";
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_nn_exit");
const BIN = args()[0];
const dir = String(file.makeTempDir("nnexit_"));
t.after(() => file.removeAll(dir));

const H = 256, I = 1024, L = 4, V = 100, P = 128;
function model(path) {
    const T = [];
    const add = (name, shape, v) => T.push({ name, shape, data: new Float32Array(shape.reduce((a, b) => a * b, 1)).fill(v) });
    add("embeddings.word_embeddings.weight", [V, H], 0.01);
    add("embeddings.position_embeddings.weight", [P, H], 0.01);
    add("embeddings.token_type_embeddings.weight", [2, H], 0.01);
    add("embeddings.LayerNorm.weight", [H], 1);
    add("embeddings.LayerNorm.bias", [H], 0);
    for (let l = 0; l < L; l++) {
        for (const [n, r, c] of [["attention.self.query", H, H], ["attention.self.key", H, H], ["attention.self.value", H, H], ["attention.output.dense", H, H], ["intermediate.dense", I, H], ["output.dense", H, I]]) {
            add("encoder.layer." + l + "." + n + ".weight", [r, c], 0.01);
            add("encoder.layer." + l + "." + n + ".bias", [r], 0.01);
        }
        for (const n of ["attention.output.LayerNorm", "output.LayerNorm"]) {
            add("encoder.layer." + l + "." + n + ".weight", [H], 1);
            add("encoder.layer." + l + "." + n + ".bias", [H], 0);
        }
    }
    const header = {};
    let off = 0;
    for (const x of T) {
        header[x.name] = { dtype: "F32", shape: x.shape, data_offsets: [off, off + x.data.byteLength] };
        off += x.data.byteLength;
    }
    let js = JSON.stringify(header);
    js += " ".repeat((8 - (js.length % 8)) % 8);
    const hb = new TextEncoder().encode(js);
    const img = new Uint8Array(8 + hb.length + off);
    new DataView(img.buffer).setBigUint64(0, BigInt(hb.length), true);
    img.set(hb, 8);
    let at = 8 + hb.length;
    for (const x of T) {
        img.set(new Uint8Array(x.data.buffer), at);
        at += x.data.byteLength;
    }
    file.writeFile(path, img);
}

const st = dir + "/m.safetensors";
model(st);
const CFG = { hidden_size: H, num_hidden_layers: L, num_attention_heads: 4, intermediate_size: I, vocab_size: V, max_position_embeddings: P };

const jobs = {
    matmul: { sizes: [4096, 6144, 8192], src: (n) => 'import { Tensor, matmul } from "dyna:nn";\nconst a = new Tensor([' + n + ", " + n + "]), b = new Tensor([" + n + ", " + n + "]);\nconst job = matmul(a, b, { threads: 1 });\n" },
    embed: { sizes: [192, 576, 1152], src: (n) => 'import { loadSafetensors, BertEncoder } from "dyna:nn";\nconst enc = await BertEncoder.create(await loadSafetensors(' + JSON.stringify(st) + '), ' + JSON.stringify(CFG) + ");\nconst job = enc.embed(new Uint32Array(" + n + " * 128).fill(1), { batch: " + n + ", threads: 1 });\n" },
};

function run(name, source, tail, extra = []) {
    const path = dir + "/" + name + ".mjs";
    file.writeFile(path, source + tail);
    const t0 = performance.now();
    const r = Exec(BIN, [...extra, path], { timeoutMs: 240000, encoding: "utf8" });
    return { ms: performance.now() - t0, code: r.code, signal: r.signal, out: String(r.stdout), err: String(r.stderr) };
}

for (const kind of ["matmul", "embed"]) {
    t.test(kind + ": a throw or a deadline with the job in flight ends the process early", async (a) => {
        let source, full;
        for (const n of jobs[kind].sizes) {
            source = jobs[kind].src(n);
            full = run(kind + "-full", source, 'await job;\nconsole.log("done");\n');
            if (full.code !== 0 || full.ms > 500) break;
        }
        a.eq(full.code, 0, "the awaited run succeeds: " + full.err.slice(0, 300));
        a.ok(full.out.includes("done"), "the awaited run finishes");
        a.ok(full.ms > 500, "the job is long enough to measure (" + full.ms.toFixed(0) + " ms)");
        const thrown = run(kind + "-throw", source, 'throw new Error("marker-exit");\n');
        a.eq(thrown.code, 1, "a throw exits 1");
        a.eq(thrown.signal, null, "no signal");
        a.ok(thrown.err.includes("marker-exit"), "the script's own error is reported: " + thrown.err.slice(0, 300));
        a.ok(!thrown.err.includes("interrupted") && !thrown.out.includes("interrupted"), "the cancelled job stays silent: " + thrown.err.slice(0, 300));
        a.ok(thrown.ms < full.ms * 0.25, "throw: " + thrown.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms for the whole job");
        const late = run(kind + "-deadline", source, 'await job;\nconsole.log("done");\n', ["--timeout-ms", "150"]);
        a.eq(late.code, 1, "the deadline fails the run through the script, not the stuck-teardown watchdog (113): " + late.err.slice(0, 300));
        a.eq(late.signal, null, "no signal");
        a.ok(!late.out.includes("done"), "nothing after the deadline runs");
        a.ok(late.ms < full.ms * 0.4, "deadline: " + late.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms for the whole job");
        print("  " + kind + " full " + full.ms.toFixed(0) + " ms, throw " + thrown.ms.toFixed(0) + " ms, deadline " + late.ms.toFixed(0) + " ms");
    }, { timeoutMs: 600000 });
}

await t.run();
