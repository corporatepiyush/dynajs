// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.findIndexFromIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-find-index-from-index-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "findIndexFromIndex", { witness: (name, r) => r });
