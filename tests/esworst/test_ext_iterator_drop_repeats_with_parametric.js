// covers: integration c:src/builtins/builtin-iterator.c -- Iterator dropRepeatsWith against the reference values
import { suite } from "../lib/kit.js";
import { replayExt } from "./replay_ext.js";
import { call } from "./ext_iterator_call.js";

await replayExt(suite("ext-iterator-drop-repeats-with-parametric"), "iterator", "Iterator ", call, "dropRepeatsWith");
