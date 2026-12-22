// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.min against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-min-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "min", { witness: (name, r) => r });
