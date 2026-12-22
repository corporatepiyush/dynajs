// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.dropWhile against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-drop-while-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "dropWhile", { witness: (name, r) => r });
