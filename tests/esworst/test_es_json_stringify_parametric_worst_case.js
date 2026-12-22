// covers: integration c:src/builtins/builtin-json.c -- JSON.stringify on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-json-stringify-worst-case"), "json", "JSON.stringify");
