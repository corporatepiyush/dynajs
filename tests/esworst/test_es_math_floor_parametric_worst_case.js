// covers: integration c:src/builtins/builtin-number.c -- Math.floor on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-floor-worst-case"), "number", "Math.floor");
