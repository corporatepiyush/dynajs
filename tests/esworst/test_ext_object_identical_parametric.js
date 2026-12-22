// covers: integration c:src/builtins/builtin-typed-array.c -- Object.identical against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";

const TYPES = { Number, String, Array, Boolean };
await replayExt(suite("ext-object-identical-parametric"), "object", "Object.", (name, r, args) => Object[name](...args), "identical", { prep: (args) => args.map((v) => (v && v.$type ? TYPES[v.$type] : v)), witness: (name, r, args) => (name === "set" ? undefined : args) });
