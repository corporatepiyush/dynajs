// covers: integration c:src/builtins/builtin-number.c -- Math.max on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-max-worst-case"), "number", "Math.max");
