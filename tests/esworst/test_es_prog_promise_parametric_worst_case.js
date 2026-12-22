// covers: integration c:src/builtins/builtin-promise.c -- conformance ECMAScript promise: generated programs against a
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-promise-worst-case"), "promise");
