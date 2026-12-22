// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.indexBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-index-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "indexBy", { witness: (name, r) => r });
