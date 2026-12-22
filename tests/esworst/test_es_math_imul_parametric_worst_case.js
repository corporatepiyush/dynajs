// covers: integration c:src/builtins/builtin-number.c -- Math.imul on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-imul-worst-case"), "number", "Math.imul");
