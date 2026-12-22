// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.unnest against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-unnest-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "unnest", { witness: (name, r) => r });
