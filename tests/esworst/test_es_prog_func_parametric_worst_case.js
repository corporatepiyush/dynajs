// covers: integration c:src/serialize/bc_read.inc.c -- conformance ECMAScript func: generated programs against a refe
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-func-worst-case"), "func");
