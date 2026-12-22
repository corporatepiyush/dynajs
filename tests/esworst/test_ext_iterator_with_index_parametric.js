// covers: integration c:src/builtins/builtin-iterator.c -- Iterator withIndex against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";
import { call } from "./ext_iterator_call.js";

await replayExt(suite("ext-iterator-with-index-parametric"), "iterator", "Iterator ", call, "withIndex");
