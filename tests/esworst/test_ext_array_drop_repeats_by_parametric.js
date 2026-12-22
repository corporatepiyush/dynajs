// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.dropRepeatsBy against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-drop-repeats-by-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "dropRepeatsBy", { witness: (name, r) => r });
