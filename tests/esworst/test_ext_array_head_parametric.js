// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.head against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-head-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "head", { witness: (name, r) => r });
