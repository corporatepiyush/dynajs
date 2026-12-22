// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.tail against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-tail-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "tail", { witness: (name, r) => r });
