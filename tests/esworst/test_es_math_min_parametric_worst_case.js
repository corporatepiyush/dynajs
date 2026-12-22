// covers: integration c:src/builtins/builtin-number.c -- Math.min on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-min-worst-case"), "number", "Math.min");
