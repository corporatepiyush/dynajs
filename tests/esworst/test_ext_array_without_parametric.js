// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.without against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-without-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "without", { witness: (name, r) => r });
