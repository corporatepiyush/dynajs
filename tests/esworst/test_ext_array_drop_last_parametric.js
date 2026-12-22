// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.dropLast against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-drop-last-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "dropLast", { witness: (name, r) => r });
