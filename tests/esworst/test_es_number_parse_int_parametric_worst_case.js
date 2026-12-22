// covers: integration c:src/builtins/builtin-number.c -- Number.parseInt on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-parse-int-worst-case"), "number", "Number.parseInt");
