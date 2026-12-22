// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.union against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-union-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "union", { witness: (name, r) => r });
