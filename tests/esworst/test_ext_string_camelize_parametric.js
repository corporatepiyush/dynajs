// covers: integration c:src/builtins/builtin-string.c -- String camelize against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-string-camelize-parametric"), "string", "String ", (name, s, a) => { const v = s[name === "toNumber base" ? "toNumber" : name](...a); return name === "localeCompare" ? Math.sign(v) : v; }, "camelize");
