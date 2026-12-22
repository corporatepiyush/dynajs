// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.pluck against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-pluck-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "pluck", { witness: (name, r) => r });
