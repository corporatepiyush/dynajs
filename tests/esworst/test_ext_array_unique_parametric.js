// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.unique against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-unique-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "unique", { witness: (name, r) => r });
