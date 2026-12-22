// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.difference against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-difference-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "difference", { witness: (name, r) => r });
