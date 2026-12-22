// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.mapFromIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-map-from-index-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "mapFromIndex", { witness: (name, r) => r });
