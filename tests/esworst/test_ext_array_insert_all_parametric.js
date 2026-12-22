// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.insertAll against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-insert-all-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "insertAll", { witness: (name, r) => r });
