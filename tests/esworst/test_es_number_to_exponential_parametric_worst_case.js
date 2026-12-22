// covers: integration c:src/builtins/builtin-number.c -- Number.prototype.toExponential on hostile receivers and argume
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-number-to-exponential-worst-case"), "number", "Number.prototype.toExponential");
