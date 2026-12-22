// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.toString on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-to-string-worst-case"), "regexp", "RegExp.prototype.toString");
