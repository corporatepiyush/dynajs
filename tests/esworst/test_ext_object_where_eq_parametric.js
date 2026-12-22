// covers: integration c:src/builtins/builtin-typed-array.c -- Object.whereEq against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

const TYPES = { Number, String, Array, Boolean };
await replayExt(suite("ext-object-where-eq-parametric"), "object", "Object.", (name, r, args) => Object[name](...args), "whereEq", { prep: (args) => args.map((v) => (v && v.$type ? TYPES[v.$type] : v)), witness: (name, r, args) => (name === "set" ? undefined : args) });
