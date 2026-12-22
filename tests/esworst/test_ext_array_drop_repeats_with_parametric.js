// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.dropRepeatsWith against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-drop-repeats-with-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "dropRepeatsWith", { witness: (name, r) => r });
