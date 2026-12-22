// covers: integration c:src/builtins/builtin-array.c -- Array.of on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-of-worst-case"), "array", "Array.of");
