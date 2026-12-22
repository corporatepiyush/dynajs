// covers: integration c:src/builtins/builtin-number.c -- Number.prototype.toFixed on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-to-fixed-worst-case"), "number", "Number.prototype.toFixed");
