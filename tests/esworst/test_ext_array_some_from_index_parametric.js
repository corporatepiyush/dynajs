// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.someFromIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-some-from-index-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "someFromIndex", { witness: (name, r) => r });
