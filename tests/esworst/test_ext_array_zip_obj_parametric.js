// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.zipObj against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-zip-obj-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "zipObj", { witness: (name, r) => r });
