// covers: integration c:src/builtins/builtin-number.c -- conformance ECMAScript operator: generated programs against a
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-operator-worst-case"), "operator");
