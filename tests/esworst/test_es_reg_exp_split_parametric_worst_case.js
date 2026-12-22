// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.@@split on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-split-worst-case"), "regexp", "RegExp.prototype.@@split");
