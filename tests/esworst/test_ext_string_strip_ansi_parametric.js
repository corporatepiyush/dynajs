// covers: integration c:src/builtins/builtin-string.c -- String stripAnsi against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-string-strip-ansi-parametric"), "string", "String ", (name, s, a) => { const v = s[name === "toNumber base" ? "toNumber" : name](...a); return name === "localeCompare" ? Math.sign(v) : v; }, "stripAnsi");
