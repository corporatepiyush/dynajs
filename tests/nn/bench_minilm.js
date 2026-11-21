// tests/nn/bench_minilm.js -- real all-MiniLM-L6-v2 throughput and memory. Needs the model in $DYNA_UGC/minilm (default .agent-work/ugc/minilm);
// without it the bench prints a skip line and exits 0. Modes: grid [threads] | text [threads] | sweep N [threads] | repeat [calls].
// sweep embeds N tokens as rows of 32 in calls of up to 32 rows (N=64 .. 1048576, rounded to whole rows of 32; one process per N); peak RSS is the whole process.
import { loadSafetensors, BertEncoder, kernel } from "dyna:nn";
import { Tokenizer } from "dyna:nlp";
import { getEnv, rusage } from "dyna:sys";
import * as file from "dyna:file";

const DIR = (getEnv("DYNA_UGC") || ".agent-work/ugc") + "/minilm/";
const MODE = scriptArgs[1] || "grid";
const MiB = (b) => (b / 1048576).toFixed(1);
const peak = () => MiB(rusage().maxrss);
const now = () => performance.now();

let seed = 12345;
const rnd = (n) => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32 * n) | 0;
const rows = (cfg, batch, seq) => Array.from({ length: batch }, () => Uint32Array.from({ length: seq }, () => 1000 + rnd(cfg.vocab_size - 1000)));
const WORDS = "the of search engine vector model city weather sunny today quickly river data memory kernel thread cache index query result document language sentence meaning small large fast slow green blue".split(" ");
const sentence = () => Array.from({ length: 4 + rnd(28) }, () => WORDS[rnd(WORDS.length)]).join(" ") + ".";

async function best(f, budgetMs, maxRuns) {
    await f();
    let min = Infinity, runs = 0;
    const end = now() + budgetMs;
    do {
        const t0 = now();
        await f();
        min = Math.min(min, now() - t0);
        runs++;
    } while (runs < maxRuns && (runs < 3 || now() < end));
    return min;
}

async function main() {
    if (!["config.json", "tokenizer.json", "model.safetensors"].every((n) => file.exists(DIR + n))) {
        console.log("SKIP: bench_minilm: no model under " + DIR);
        return;
    }
    const cfg = JSON.parse(file.readFile(DIR + "config.json"));
    let t0 = now();
    const st = await loadSafetensors(DIR + "model.safetensors");
    const stMs = now() - t0;
    t0 = now();
    const enc = await BertEncoder.create(st, cfg);
    const encMs = now() - t0;
    t0 = now();
    const tok = await Tokenizer.fromJSONOffload(DIR + "tokenizer.json");
    const tokMs = now() - t0;
    console.log("kernel " + kernel() + "; load ms: safetensors " + stMs.toFixed(1) + ", encoder " + encMs.toFixed(1) + ", tokenizer " + tokMs.toFixed(1) + "; peak RSS " + peak() + " MiB");
    const threadsOpt = (a) => (a && a !== "all" ? { threads: Number(a) } : {});

    if (MODE === "grid") {
        const opts = threadsOpt(scriptArgs[2]);
        console.log("threads " + (opts.threads || "all") + ": batch seq ms/call emb/s tokens/s workMiB");
        for (const seq of [16, 32, 128, 256])
            for (const batch of [1, 8, 32, 64]) {
                const ids = rows(cfg, batch, seq);
                const ms = await best(() => enc.embed(ids, opts), 1200, 30);
                console.log([batch, seq, ms.toFixed(2), (batch * 1000 / ms).toFixed(1), (batch * seq * 1000 / ms).toFixed(0), MiB(enc.workBytes)].join(" "));
            }
    } else if (MODE === "text") {
        const opts = threadsOpt(scriptArgs[2]), enc1 = { maxLength: 256, padding: false };
        const texts = Array.from({ length: 1024 }, sentence);
        const tokens = (await tok.encodeBatchOffload(texts, enc1)).reduce((n, x) => n + x.length, 0);
        console.log("threads " + (opts.threads || "all") + ": 1024 sentences, " + tokens + " tokens (" + (tokens / 1024).toFixed(1) + " avg): batch ms sentences/s tokenize-share");
        for (const batch of [1, 8, 32, 128]) {
            const count = batch === 1 ? 128 : 1024;
            let tokMsTotal = 0;
            t0 = now();
            for (let i = 0; i < count; i += batch) {
                const a = now();
                const ids = await tok.encodeBatchOffload(texts.slice(i, i + batch), enc1);
                tokMsTotal += now() - a;
                await enc.embed(ids, opts);
            }
            const ms = now() - t0;
            console.log([batch, ms.toFixed(0), (count * 1000 / ms).toFixed(1), (100 * tokMsTotal / ms).toFixed(2) + "%"].join(" "));
        }
    } else if (MODE === "sweep") {
        const N = Number(scriptArgs[2] || 4096), opts = threadsOpt(scriptArgs[3]);
        const seq = 32, rowsTotal = Math.max(1, N / seq | 0), calls = [];
        for (let left = rowsTotal; left > 0; left -= 32) calls.push(Math.min(32, left));
        const batches = calls.slice(0, 8).map((n) => rows(cfg, n, seq));
        const full = rows(cfg, 32, seq);
        const before = peak();
        let dim = 0;
        t0 = now();
        for (let i = 0; i < calls.length; i++) dim = (await enc.embed(batches[i] || (calls[i] === 32 ? full : full.slice(0, calls[i])), opts)).length;
        const ms = now() - t0;
        console.log("sweep N=" + rowsTotal * seq + " threads " + (opts.threads || "all") + ": " + rowsTotal + " rows, " + calls.length + " calls, ms " + ms.toFixed(1) + ", tokens/s " + (rowsTotal * seq * 1000 / ms).toFixed(0)
            + ", workMiB " + MiB(enc.workBytes) + ", peakRSS MiB " + peak() + " (before " + before + "), work bytes/token " + (enc.workBytes / Math.min(rowsTotal * seq, 1024)).toFixed(0) + ", last output " + dim);
    } else if (MODE === "repeat") {
        const calls = Number(scriptArgs[2] || 1000), ids = rows(cfg, 8, 32);
        await enc.embed(ids);
        const at = {};
        for (let i = 1; i <= calls; i++) {
            await enc.embed(ids);
            if (i === 1 || i === 10 || i === 100 || i === calls) at[i] = peak() + "/" + MiB(enc.workBytes);
        }
        console.log("repeat 8x32: peakRSS/workMiB after calls " + JSON.stringify(at));
    } else throw new RangeError("bench_minilm: unknown mode " + MODE);
    enc.close();
    st.close();
    tok.close();
}
await main();
