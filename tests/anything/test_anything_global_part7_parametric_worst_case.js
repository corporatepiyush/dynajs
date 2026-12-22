// covers: integration c:src/dyna-arg.c -- the global built-ins with hostile arguments, part 7 of 16
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-global-7-worst-case"), "global", 6, 16);
