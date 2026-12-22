// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.innerJoin against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-inner-join-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "innerJoin", { witness: (name, r) => r });
