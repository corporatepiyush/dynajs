// covers: integration c:src/builtins/builtin-date.c -- Date.UTC on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-date-utc-worst-case"), "date", "Date.UTC");
