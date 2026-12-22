// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.reject against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-reject-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "reject", { witness: (name, r) => r });
