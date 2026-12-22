// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.transpose against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-transpose-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "transpose", { witness: (name, r) => r });
