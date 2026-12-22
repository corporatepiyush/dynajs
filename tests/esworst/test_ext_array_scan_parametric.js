// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.scan against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-scan-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "scan", { witness: (name, r) => r });
