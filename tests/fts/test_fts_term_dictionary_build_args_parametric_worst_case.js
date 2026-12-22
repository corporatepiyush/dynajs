// covers: dyna:fts.TermDictionary.build
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:fts";

const ENTRIES = () => [["apple", 1], ["apply", 2], ["banana", 3n], ["é漢", 4]];

await hostile(suite("fts-term-dictionary-build-args-worst-case"), M.TermDictionary.build, () => [ENTRIES()]);
