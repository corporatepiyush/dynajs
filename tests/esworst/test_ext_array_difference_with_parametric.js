// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.differenceWith against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-difference-with-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "differenceWith", { witness: (name, r) => r });
