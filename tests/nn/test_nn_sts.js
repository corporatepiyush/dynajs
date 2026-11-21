// timeout: 600
// slots: 2
// covers: dyna:nn.BertEncoder.embed dyna:nlp.Tokenizer.encodeBatchOffload c:src/core/tensork/tensork-bert.c -- all-MiniLM-L6-v2 on the STS benchmark test split against the published correlation
// ORACLE: the published MTEB result for sentence-transformers/all-MiniLM-L6-v2 (model revision 8b3219a9, dataset mteb/stsbenchmark-sts at b0fddb56, test split):
// cosine_spearman 0.8203247283076371, cosine_pearson 0.8274064239694425.
//   https://github.com/embeddings-benchmark/results/blob/main/results/sentence-transformers__all-MiniLM-L6-v2/8b3219a92973c328a8e22fadcfa821b5dc75636a/STSBenchmark.json
// Data (never committed): $DYNA_UGC/stsbenchmark/test.jsonl.gz (or test.jsonl), 63.2 kB, 1379 rows of sentence1, sentence2, score, from
//   https://huggingface.co/datasets/mteb/stsbenchmark-sts/resolve/b0fddb56ed78048fa8b90373c8a3cfc37b684831/test.jsonl.gz
// Model files as in test_nn_minilm.js. Without data or model those cases SKIP (counted).
import { suite } from "../lib/kit.js";
import { loadSafetensors, BertEncoder } from "dyna:nn";
import { Tokenizer } from "dyna:nlp";
import { gzip, gunzip } from "dyna:compress";
import { SHA256Hex } from "dyna:hash";
import { getEnv } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_nn_sts");
const UGC = getEnv("DYNA_UGC") || ".agent-work/ugc";
const MODEL = UGC + "/minilm/";
const DATA = UGC + "/stsbenchmark/";
const PUBLISHED = { spearman: 0.8203247283076371, pearson: 0.8274064239694425, rows: 1379 };

function pearson(x, y) {
    const n = x.length;
    let mx = 0, my = 0;
    for (let i = 0; i < n; i++) {
        mx += x[i] / n;
        my += y[i] / n;
    }
    let xy = 0, xx = 0, yy = 0;
    for (let i = 0; i < n; i++) {
        xy += (x[i] - mx) * (y[i] - my);
        xx += (x[i] - mx) ** 2;
        yy += (y[i] - my) ** 2;
    }
    return xy / Math.sqrt(xx * yy);
}

function ranks(v) {
    const order = Array.from(v, (_, i) => i).sort((a, b) => v[a] - v[b]);
    const r = new Float64Array(v.length);
    for (let i = 0; i < order.length;) {
        let j = i + 1;
        while (j < order.length && v[order[j]] === v[order[i]]) j++;
        for (let k = i; k < j; k++) r[order[k]] = (i + j + 1) / 2;
        i = j;
    }
    return r;
}
const spearman = (x, y) => pearson(ranks(x), ranks(y));

function readRows(dir) {
    const gz = dir + "test.jsonl.gz", plain = dir + "test.jsonl";
    const path = file.exists(gz) ? gz : file.exists(plain) ? plain : null;
    if (!path) return null;
    const bytes = file.readFile(path, { bytes: true });
    const text = path === gz ? gunzip(bytes, { asString: true, maxOutputBytes: 1 << 24 }) : new TextDecoder().decode(bytes);
    const rows = text.split("\n").filter((l) => l.trim()).map((l, i) => {
        const r = JSON.parse(l);
        if (typeof r.sentence1 !== "string" || typeof r.sentence2 !== "string" || !Number.isFinite(r.score)) throw new Error(path + ": line " + (i + 1) + " lacks sentence1, sentence2 or score");
        return r;
    });
    return { path, rows, sha256: SHA256Hex(bytes) };
}

async function cosines(a, rows) {
    const missing = ["config.json", "tokenizer.json", "model.safetensors"].filter((n) => !file.exists(MODEL + n));
    if (missing.length) a.skip("minilm: " + missing.join(", ") + " missing under " + MODEL);
    const cfg = JSON.parse(file.readFile(MODEL + "config.json"));
    const st = await loadSafetensors(MODEL + "model.safetensors");
    const enc = await BertEncoder.create(st, cfg);
    const tok = await Tokenizer.fromJSONOffload(MODEL + "tokenizer.json");
    try {
        const texts = rows.flatMap((r) => [r.sentence1, r.sentence2]), H = enc.dim;
        const v = new Float32Array(texts.length * H);
        for (let i = 0; i < texts.length; i += 64) v.set(await enc.embed(await tok.encodeBatchOffload(texts.slice(i, i + 64), { maxLength: 256, padding: false })), i * H);
        return rows.map((_, i) => {
            let ab = 0, aa = 0, bb = 0;
            for (let d = 0; d < H; d++) {
                const p = v[2 * i * H + d], q = v[(2 * i + 1) * H + d];
                ab += p * q;
                aa += p * p;
                bb += q * q;
            }
            return ab / Math.sqrt(aa * bb);
        });
    } finally {
        enc.close();
        st.close();
        tok.close();
    }
}

t.test("correlations: hand values with ties", (a) => {
    const x = [1, 2, 3, 4, 5], y = [5, 6, 7, 8, 7];
    a.deep(Array.from(ranks(y)), [1, 2, 3.5, 5, 3.5]);
    a.ok(Math.abs(spearman(x, y) - 0.8207826816681233) < 1e-12, "scipy.stats.spearmanr documentation example: " + spearman(x, y));
    a.ok(Math.abs(pearson(x, y) - 6 / Math.sqrt(52)) < 1e-12, "pearson " + pearson(x, y));
    a.eq(spearman(x, [10, 20, 30, 40, 50]), 1);
    a.ok(Math.abs(spearman(x, [5, 4, 3, 2, 1]) + 1) < 1e-12);
});

t.test("the scoring path on a generated gzip file", async (a) => {
    const rows = [
        { sentence1: "A man is playing a guitar.", sentence2: "A man is playing a guitar.", score: 5 },
        { sentence1: "A man is playing a guitar.", sentence2: "Someone plays the guitar.", score: 4 },
        { sentence1: "A man is playing a guitar.", sentence2: "A woman is playing a flute.", score: 1.5 },
        { sentence1: "A man is playing a guitar.", sentence2: "Stock markets fell sharply on Monday.", score: 0 },
    ];
    const dir = String(file.makeTempDir("nnsts_"));
    try {
        a.eq(readRows(dir + "/"), null, "no data file");
        file.writeFile(dir + "/test.jsonl.gz", gzip(rows.map((r) => JSON.stringify(r)).join("\n") + "\n"));
        const got = readRows(dir + "/");
        a.eq(got.rows.length, 4);
        const c = await cosines(a, got.rows);
        a.ok(Math.abs(c[0] - 1) < 1e-6, "identical sentences: " + c[0]);
        a.eq(spearman(c, got.rows.map((r) => r.score)), 1, "cosines " + c.map((v) => v.toFixed(3)).join(" "));
    } finally {
        file.removeAll(dir);
    }
});

t.test("published: STS benchmark test split with all-MiniLM-L6-v2 (needs the dataset)", async (a) => {
    const data = readRows(DATA);
    if (!data) a.skip("stsbenchmark: test.jsonl.gz missing under " + DATA);
    a.eq(data.rows.length, PUBLISHED.rows, data.path);
    const c = await cosines(a, data.rows), gold = data.rows.map((r) => r.score);
    const s = spearman(c, gold), p = pearson(c, gold);
    console.log("stsbenchmark test: " + data.rows.length + " pairs, sha256 " + data.sha256 + ", spearman " + s + " (published " + PUBLISHED.spearman + "), pearson " + p + " (published " + PUBLISHED.pearson + ")");
    a.ok(Math.abs(s - PUBLISHED.spearman) <= 1e-3, "spearman " + s);
    a.ok(Math.abs(p - PUBLISHED.pearson) <= 1e-3, "pearson " + p);
});

await t.run();
