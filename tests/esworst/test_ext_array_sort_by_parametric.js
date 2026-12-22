// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.sortBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-sort-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "sortBy", { witness: (name, r) => r });
