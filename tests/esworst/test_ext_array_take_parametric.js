// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.take against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-take-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "take", { witness: (name, r) => r });
