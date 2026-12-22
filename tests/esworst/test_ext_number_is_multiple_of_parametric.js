// covers: integration c:src/builtins/builtin-number.c -- Number isMultipleOf against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

await replayExt(suite("ext-number-is-multiple-of-parametric"), "number", "Number ", (name, r, args) => (name === "Number.range" ? Number.range(...args) : r[name](...args)), "isMultipleOf");
