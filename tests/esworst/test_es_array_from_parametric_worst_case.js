// covers: integration c:src/builtins/builtin-array.c -- Array.from on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-array-from-worst-case"), "array", "Array.from");
