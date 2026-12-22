// covers: integration c:src/builtins/builtin-number.c -- Math.sqrt on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-sqrt-worst-case"), "number", "Math.sqrt");
