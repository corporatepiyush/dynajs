// covers: integration c:src/dyna-arg.c -- the global built-ins with hostile arguments, part 10 of 16
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-global-10-worst-case"), "global", 9, 16);
