// covers: integration c:src/builtins/builtin-number.c -- Math.sign on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-sign-worst-case"), "number", "Math.sign");
