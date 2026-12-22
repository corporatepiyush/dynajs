// covers: contract dyna:nn.* -- every export with hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-nn-worst-case"), "nn");
