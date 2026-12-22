// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.exec on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-exec-worst-case"), "regexp", "RegExp.prototype.exec");
