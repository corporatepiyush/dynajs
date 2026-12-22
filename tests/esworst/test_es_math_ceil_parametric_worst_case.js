// covers: integration c:src/builtins/builtin-number.c -- Math.ceil on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-ceil-worst-case"), "number", "Math.ceil");
