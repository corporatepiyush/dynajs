// covers: integration c:src/builtins/builtin-number.c -- Math.f16round on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-math-f16round-worst-case"), "number", "Math.f16round");
