// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.@@match on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-match-worst-case"), "regexp", "RegExp.prototype.@@match");
