// Child of test_yaml_fuzz_parametric_worst_case.js: parses one batch; args are the kind and the batch number.
import "./data_yaml_toml.js";
import { load } from "../lib/memory.js";
import { inputs, words } from "../lib/inputs.js";
import * as Y from "dyna:yaml";

const [kind, batch] = [scriptArgs[1], Number(scriptArgs[2])];
const tryParse = (s) => {
    console.log("INPUT " + JSON.stringify(s));
    try { Y.parseAll(s); } catch (e) { if (!(e instanceof Error)) throw e; }
};
if (kind === "edits") {
    const D = load("yaml/yaml");
    const A = "[]{}:,-?#&*!|>'\"%@` \n\t\\a1.";
    const picks = words("yaml/fuzz_edits_" + batch, 20, 3);
    for (let i = batch * 101; i < D.cases.length; i += 1111) {
        const s = Y.stringify(D.cases[i].v).slice(0, 300);
        for (let n = 0; n <= s.length; n += 1 + (s.length >> 6)) tryParse(s.slice(0, n));
        for (const [w, c, cut] of picks) {
            const at = w % (s.length + 1);
            tryParse(s.slice(0, at) + A[c % A.length] + s.slice(at + (cut % 2)));
        }
    }
} else {
    const list = inputs("yaml/fuzz_soup_" + batch, 300, (rng) => {
        const A = ["- ", ": ", "? ", "[", "]", "{", "}", ",", "\n", " ", "  ", "|", ">", "'", "\"", "#", "a", "1", "---\n", "...\n", "\t", "!", "%"];
        let s = "";
        for (let k = rng.int(20); k > 0; k--) s += A[rng.int(A.length)];
        return s;
    });
    for (const s of list) {
        tryParse(s);
    }
}
console.log("DONE");
