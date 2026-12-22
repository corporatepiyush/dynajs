// covers: integration c:src/builtins/builtin-number.c -- Math.trunc on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-trunc-worst-case"), "number", "Math.trunc");
