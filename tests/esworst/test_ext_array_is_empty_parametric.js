// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.isEmpty against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-is-empty-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "isEmpty", { witness: (name, r) => r });
