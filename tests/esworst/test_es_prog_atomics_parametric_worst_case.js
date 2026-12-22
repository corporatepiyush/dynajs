// covers: integration c:src/builtins/builtin-atomics.c -- conformance ECMAScript atomics: generated programs against a
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-atomics-worst-case"), "atomics");
