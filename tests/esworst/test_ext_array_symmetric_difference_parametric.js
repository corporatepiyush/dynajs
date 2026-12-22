// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.symmetricDifference against the reference value
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-symmetric-difference-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "symmetricDifference", { witness: (name, r) => r });
