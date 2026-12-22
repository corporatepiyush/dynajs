// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.groupBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-group-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "groupBy", { witness: (name, r) => r });
