// covers: integration c:src/builtins/builtin-typed-array.c -- conformance ECMAScript base64: generated programs against
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-base64-worst-case"), "base64");
