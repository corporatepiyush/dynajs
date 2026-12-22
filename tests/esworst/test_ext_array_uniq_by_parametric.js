// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.uniqBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-uniq-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "uniqBy", { witness: (name, r) => r });
