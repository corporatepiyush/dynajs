// covers: integration c:src/builtins/builtin-array.c -- Array.prototype.intersperse against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-array-intersperse-parametric"), "array", "Array.prototype.", (name, r, args) => r[name](...args), "intersperse", { witness: (name, r) => r });
