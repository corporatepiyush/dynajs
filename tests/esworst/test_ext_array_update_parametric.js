// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.update against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-update-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "update", { witness: (name, r) => r });
