// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.last against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-last-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "last", { witness: (name, r) => r });
