// covers: integration c:src/builtins/builtin-promise.c -- conformance ECMAScript uri: generated programs against a refer
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-uri-worst-case"), "uri");
