// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.takeLast against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-take-last-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "takeLast", { witness: (name, r) => r });
