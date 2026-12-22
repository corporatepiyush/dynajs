// covers: integration c:src/builtins/builtin-regexp.c -- RegExp.prototype.test on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-reg-exp-test-worst-case"), "regexp", "RegExp.prototype.test");
