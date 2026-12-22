// covers: dyna:fts.TermDictionary.open
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:fts";

const ENTRIES = () => [["apple", 1], ["apply", 2], ["banana", 3n], ["é漢", 4]];

await damaged(suite("fts-term-dictionary-open-damage-worst-case"), async (u) => { const d = await M.TermDictionary.open(u); try { d.has("apple"); d.prefix("a"); d.fuzzy("aple"); } finally { d.close(); } }, await (async () => { const d = await M.TermDictionary.build(ENTRIES()); try { return d.serialize(); } finally { d.close(); } })(), { name: "TermDictionary.open" });
