// covers: integration c:src/builtins/builtin-number.c -- Math.round on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-round-worst-case"), "number", "Math.round");
