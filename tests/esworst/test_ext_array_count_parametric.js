// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.count against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-count-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "count", { witness: (name, r) => r });
