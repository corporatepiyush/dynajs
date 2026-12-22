// covers: integration c:src/builtins/builtin-json.c -- JSON.parse on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-json-parse-worst-case"), "json", "JSON.parse");
