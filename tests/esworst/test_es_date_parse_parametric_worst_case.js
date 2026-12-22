// covers: integration c:src/builtins/builtin-date.c -- Date.parse on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-parse-worst-case"), "date", "Date.parse");
