// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.max against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-max-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "max", { witness: (name, r) => r });
