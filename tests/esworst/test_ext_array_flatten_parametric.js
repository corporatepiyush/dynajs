// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.flatten against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-flatten-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "flatten", { witness: (name, r) => r });
