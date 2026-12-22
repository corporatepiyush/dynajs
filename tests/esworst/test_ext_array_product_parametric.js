// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.product against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-product-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "product", { witness: (name, r) => r });
