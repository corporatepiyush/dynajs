// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.splitEvery against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-split-every-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "splitEvery", { witness: (name, r) => r });
