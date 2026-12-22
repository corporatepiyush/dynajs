// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.@@search on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-search-worst-case"), "regexp", "RegExp.prototype.@@search");
