// covers: integration c:src/builtins/builtin-date.c -- Date.prototype.toJSON on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-to-json-worst-case"), "date", "Date.prototype.toJSON");
