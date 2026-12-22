// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.prepend against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-prepend-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "prepend", { witness: (name, r) => r });
