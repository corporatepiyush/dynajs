// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.compact against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-compact-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "compact", { witness: (name, r) => r });
