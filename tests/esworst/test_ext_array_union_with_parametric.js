// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.unionWith against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-union-with-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "unionWith", { witness: (name, r) => r });
