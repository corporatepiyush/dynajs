// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.symmetricDifferenceWith against the reference v
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-symmetric-difference-with-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "symmetricDifferenceWith", { witness: (name, r) => r });
