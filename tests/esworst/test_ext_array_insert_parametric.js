// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.insert against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-insert-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "insert", { witness: (name, r) => r });
