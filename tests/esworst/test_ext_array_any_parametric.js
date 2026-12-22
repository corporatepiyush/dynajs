// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.any against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-any-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "any", { witness: (name, r) => r });
