// timeout: 600
// solo: wall-time ratios between a cancelled and a completed run
// covers: c:src/modules/nlp/nlp-batch.c c:src/core/textk/textk-batch.c -- a script that ends with a tokeniser batch in flight does not wait for the whole batch
// ORACLE: each job runs in a child dynajs: awaited to the end, and left in flight while the script throws (or while --timeout-ms expires). The CLI joins the compute thread at
// teardown, so without the stop hook the second run costs as much as the first. The synchronous call must stop at the deadline through the script, not through the watchdog (113).
// Mutants killed: the stop hook ignored, the batch not moved off the calling thread.
import { suite } from "../lib/kit.js";
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_nlp_batch_exit");
const BIN = args()[0];
const dir = String(file.makeTempDir("nlpexit_"));
t.after(() => file.removeAll(dir));

const SPEC = JSON.stringify({ pre_tokenizer: { type: "BertPreTokenizer" }, model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab: { "[UNK]": 0, abc: 1, "##d": 2, ab: 3, "##c": 4 } } });
const HEAD = 'import { Tokenizer } from "dyna:nlp";\nconst tok = Tokenizer.fromJSON(new TextEncoder().encode(' + JSON.stringify(SPEC) + '));\nconst doc = "abcd ab abc zzzz ".repeat(1000);\n';

function run(name, source, extra) {
    const path = dir + "/" + name + ".mjs";
    file.writeFile(path, source);
    const t0 = performance.now();
    const r = Exec(BIN, [...extra, path], { timeoutMs: 240000, encoding: "utf8" });
    return { ms: performance.now() - t0, code: r.code, signal: r.signal, out: String(r.stdout), err: String(r.stderr) };
}

for (const threads of [["--io-threads", "1"], []]) {
    const label = threads.length ? "one thread" : "all cpus";
    t.test(label + ": a throw or a deadline with the batch in flight ends the process early", async (a) => {
        let src, full;
        for (const n of [4000, 12000, 36000, 108000, 216000, 432000]) {
            src = HEAD + "const job = tok.encodeBatchFullOffload(Array(" + n + ").fill(doc), { maxLength: 8 });\n";
            full = run("full", src + 'await job;\nconsole.log("done");\n', threads);
            if (full.code !== 0 || full.ms > 700) break;
        }
        a.eq(full.code, 0, "the awaited run succeeds: " + full.err.slice(0, 300));
        a.ok(full.out.includes("done") && full.ms > 700, "the batch is long enough to measure (" + full.ms.toFixed(0) + " ms)");
        const thrown = run("throw", src + 'throw new Error("marker-exit");\n', threads);
        a.eq(thrown.code, 1, "a throw exits 1");
        a.eq(thrown.signal, null);
        a.ok(thrown.err.includes("marker-exit"), thrown.err.slice(0, 300));
        a.ok(!thrown.err.includes("interrupted") && !thrown.out.includes("interrupted"), "the cancelled batch stays silent: " + thrown.err.slice(0, 300));
        a.ok(thrown.ms < full.ms * 0.35, "throw: " + thrown.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms");
        const late = run("deadline", src + 'await job;\nconsole.log("done");\n', [...threads, "--timeout-ms", "150"]);
        a.eq(late.code, 1, "the deadline fails the run through the script, not the watchdog (113): " + late.err.slice(0, 300));
        a.ok(!late.out.includes("done"));
        a.ok(late.ms < full.ms * 0.5, "deadline: " + late.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms");
        const sync = run("sync", HEAD + "tok.encodeBatchFull(Array(" + (src.match(/Array\((\d+)\)/)[1]) + ').fill(doc), { maxLength: 8 });\nconsole.log("done");\n', [...threads, "--timeout-ms", "150"]);
        a.eq(sync.code, 1, "the synchronous call stops between rows: " + sync.code + " " + sync.err.slice(0, 300));
        a.ok(!sync.out.includes("done"));
        a.ok(sync.ms < full.ms * 0.6, "sync deadline: " + sync.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms");
        print("  " + label + " full " + full.ms.toFixed(0) + " ms, throw " + thrown.ms.toFixed(0) + " ms, deadline " + late.ms.toFixed(0) + " ms, sync deadline " + sync.ms.toFixed(0) + " ms");
    }, { timeoutMs: 600000 });
}

t.test("no pool (--io-threads 0): the inline offload stops at the deadline", async (a) => {
    const src = HEAD + 'await tok.encodeBatchFullOffload(Array(108000).fill(doc), { maxLength: 8 });\nconsole.log("done");\n';
    const r = run("inline", src, ["--io-threads", "0", "--timeout-ms", "150"]);
    a.eq(r.code, 1, "stopped through the script: " + r.code + " " + r.err.slice(0, 300));
    a.ok(!r.out.includes("done") && r.err.includes("interrupted"), r.err.slice(0, 300));
    a.ok(r.ms < 700, "well before the whole batch (" + r.ms.toFixed(0) + " ms)");
}, { timeoutMs: 600000 });

await t.run();
