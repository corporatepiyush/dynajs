// covers: integration c:src/builtins/builtin-number.c -- BigInt.prototype.toString on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-big-int-to-string-worst-case"), "number", "BigInt.prototype.toString");
