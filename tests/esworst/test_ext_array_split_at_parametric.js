// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.splitAt against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-split-at-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "splitAt", { witness: (name, r) => r });
