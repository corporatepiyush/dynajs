// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.findFromIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-find-from-index-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "findFromIndex", { witness: (name, r) => r });
