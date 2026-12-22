// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.partition against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-partition-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "partition", { witness: (name, r) => r });
