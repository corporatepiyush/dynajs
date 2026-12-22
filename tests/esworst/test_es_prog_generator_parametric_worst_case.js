// covers: integration c:src/vm/interpreter.inc.c -- conformance ECMAScript generator: generated programs against a
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-generator-worst-case"), "generator");
