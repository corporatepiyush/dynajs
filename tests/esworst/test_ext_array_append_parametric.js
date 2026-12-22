// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.append against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-append-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "append", { witness: (name, r) => r });
