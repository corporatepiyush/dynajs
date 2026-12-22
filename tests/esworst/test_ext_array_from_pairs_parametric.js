// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.fromPairs against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-from-pairs-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "fromPairs", { witness: (name, r) => r });
