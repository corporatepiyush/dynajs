// covers: integration c:src/builtins/builtin-number.c -- Math.clz32 on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-clz32-worst-case"), "number", "Math.clz32");
