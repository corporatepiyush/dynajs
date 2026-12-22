// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.escape on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-escape-worst-case"), "regexp", "RegExp.escape");
