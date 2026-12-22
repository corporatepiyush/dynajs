// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.intersect against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-intersect-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "intersect", { witness: (name, r) => r });
