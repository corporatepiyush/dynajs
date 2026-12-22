// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.splitWhen against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-split-when-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "splitWhen", { witness: (name, r) => r });
