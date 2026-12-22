// covers: integration c:src/builtins/builtin-weakref.c -- conformance ECMAScript weak: generated programs against a ref
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-weak-worst-case"), "weak");
