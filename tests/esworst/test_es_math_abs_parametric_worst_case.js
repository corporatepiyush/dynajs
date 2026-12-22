// covers: integration c:src/builtins/builtin-number.c -- Math.abs on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-abs-worst-case"), "number", "Math.abs");
