// covers: integration c:src/builtins/builtin-number.c -- BigInt.asUintN on hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { replay } from "./replay.js";

await replay(suite("es-big-int-as-uint-n-worst-case"), "number", "BigInt.asUintN");
