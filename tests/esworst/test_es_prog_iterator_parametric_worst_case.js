// covers: integration c:src/builtins/builtin-iterator.c -- conformance ECMAScript iterator: generated programs against
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-iterator-worst-case"), "iterator");
