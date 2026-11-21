// timeout: 600
// solo: 300 MB of input per child process
// covers: c:src/modules/nlp/nlp-module.c c:src/modules/nlp/nlp-hf.c c:src/modules/nlp/nlp-async.c -- a deadline ends encodeBatch and encodeBatchOffload between texts
// ORACLE: without the stop check the batch outlives the watchdog grace and the child ends with 113 ("terminating"); with it the script fails with exit 1.
// The synchronous call is also timed against a run without a deadline: a check whose answer is ignored still raises the interrupt, only after the last text.
// Mutants killed: the stop check removed from the sync tiktoken loop, the sync HF loop, the tiktoken job and the HF job.
import { suite } from "../lib/kit.js";
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("test_nlp_interrupt");
const dir = String(file.makeTempDir("nlpint_"));
t.after(() => file.removeAll(dir));
const LIB = String(file.realPath("tests/lib/nlp-ref.js"));

const DOC = `let seed = 1, doc = "";
const parts = [];
for (let i = 0; i < 170000; i++) { seed = (seed * 48271) % 2147483647; parts.push("abcd".slice(seed % 3) + (seed % 997).toString(36)); }
doc = parts.join(" ");
const docs = Array(300).fill(doc);
`;
const TIK = `import { tinyVocab } from ${JSON.stringify(LIB)};
const tok = Tokenizer.fromTiktoken(tinyVocab(["ab", "bc", "abc"]));
`;
const HF = `const tok = Tokenizer.fromJSON(new TextEncoder().encode(JSON.stringify({ pre_tokenizer: { type: "BertPreTokenizer" }, model: { type: "WordPiece", unk_token: "[UNK]", continuing_subword_prefix: "##", max_input_chars_per_word: 100, vocab: { "[UNK]": 0, abc: 1, "##d": 2, ab: 3, "##c": 4 } } })));
`;

for (const [kind, make] of [["tiktoken", TIK], ["fromJSON", HF]])
    for (const [call, flags] of [["encodeBatch", []], ["encodeBatchOffload", []], ["encodeBatchOffload", ["--io-threads", "0"]]])
        t.test(kind + " " + call + " " + flags.join(" ") + ": --timeout-ms ends it", (a) => {
            const path = dir + "/c.mjs";
            file.writeFile(path, 'import { Tokenizer } from "dyna:nlp";\n' + make + DOC + "const r = await tok." + call + '(docs);\nconsole.log("done", r.length);\n');
            const timed = (extra) => { const t0 = performance.now(); const r = Exec(args()[0], [...flags, ...extra, path], { timeoutMs: 240000, encoding: "utf8" }); return { ...r, ms: performance.now() - t0 }; };
            const r = timed(["--timeout-ms", "400"]);
            if (call === "encodeBatch") {
                const full = timed([]);
                a.eq(full.code, 0, "without a deadline it finishes: " + String(full.stderr).slice(0, 300));
                a.ok(r.ms < full.ms * 0.6, "it stops early, not after the last text: " + r.ms.toFixed(0) + " ms against " + full.ms.toFixed(0) + " ms");
            }
            const err = String(r.stderr);
            a.eq(r.signal, null);
            a.eq(r.code, 1, "stopped by the script, not the watchdog: " + r.code + " " + err.slice(0, 300));
            a.ok(!String(r.stdout).includes("done"), "the batch did not finish first");
            a.ok(err.includes("interrupted") && !err.includes("terminating"), err.slice(0, 300));
        }, { timeoutMs: 600000 });

await t.run();
