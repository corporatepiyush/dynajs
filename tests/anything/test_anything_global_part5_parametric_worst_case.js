// covers: integration c:src/dyna-arg.c -- the global built-ins with hostile arguments, part 5 of 16
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-global-5-worst-case"), "global", 4, 16);
