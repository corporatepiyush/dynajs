// covers: integration c:src/builtins/builtin-string.c -- String indexOfAny against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-string-index-of-any-parametric"), "string", "String ", (name, s, a) => { const v = s[name === "toNumber base" ? "toNumber" : name](...a); return name === "localeCompare" ? Math.sign(v) : v; }, "indexOfAny");
