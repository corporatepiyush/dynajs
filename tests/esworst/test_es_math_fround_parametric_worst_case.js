// covers: integration c:src/builtins/builtin-number.c -- Math.fround on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-fround-worst-case"), "number", "Math.fround");
