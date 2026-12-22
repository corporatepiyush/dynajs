// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.reduceBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-reduce-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "reduceBy", { witness: (name, r) => r });
