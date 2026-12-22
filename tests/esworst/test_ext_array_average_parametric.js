// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.average against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-average-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "average", { witness: (name, r) => r });
