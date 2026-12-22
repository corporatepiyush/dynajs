// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.swap against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-swap-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "swap", { witness: (name, r) => r });
