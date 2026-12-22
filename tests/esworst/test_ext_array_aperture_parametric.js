// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.aperture against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-aperture-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "aperture", { witness: (name, r) => r });
