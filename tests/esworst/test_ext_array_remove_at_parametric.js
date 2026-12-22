// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.removeAt against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-remove-at-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "removeAt", { witness: (name, r) => r });
