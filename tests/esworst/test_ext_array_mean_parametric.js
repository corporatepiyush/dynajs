// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.mean against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-mean-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "mean", { witness: (name, r) => r });
