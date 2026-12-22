// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.adjust against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-adjust-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "adjust", { witness: (name, r) => r });
