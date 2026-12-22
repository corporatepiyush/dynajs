// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.sum against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-sum-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "sum", { witness: (name, r) => r });
