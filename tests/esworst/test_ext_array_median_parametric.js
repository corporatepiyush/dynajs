// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.median against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-median-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "median", { witness: (name, r) => r });
