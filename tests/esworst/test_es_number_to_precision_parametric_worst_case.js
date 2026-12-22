// covers: integration c:src/builtins/builtin-number.c -- Number.prototype.toPrecision on hostile receivers and argument
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-to-precision-worst-case"), "number", "Number.prototype.toPrecision");
