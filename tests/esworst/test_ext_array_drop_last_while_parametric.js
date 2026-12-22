// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.dropLastWhile against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-drop-last-while-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "dropLastWhile", { witness: (name, r) => r });
