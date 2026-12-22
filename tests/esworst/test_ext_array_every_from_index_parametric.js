// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.everyFromIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-every-from-index-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "everyFromIndex", { witness: (name, r) => r });
