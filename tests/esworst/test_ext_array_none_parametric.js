// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.none against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-none-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "none", { witness: (name, r) => r });
