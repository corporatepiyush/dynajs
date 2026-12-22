// covers: contract dyna:oauth2.* -- every export with hostile receivers and arguments
import { suite } from "../lib/kit.js";
import { sweep } from "./sweep.js";

await sweep(suite("anything-oauth2-worst-case"), "oauth2");
