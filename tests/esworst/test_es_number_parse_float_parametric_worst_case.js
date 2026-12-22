// covers: integration c:src/builtins/builtin-number.c -- Number.parseFloat on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-parse-float-worst-case"), "number", "Number.parseFloat");
