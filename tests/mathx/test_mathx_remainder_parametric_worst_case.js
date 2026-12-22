// covers: dyna:mathx.remainder
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-remainder-edges-worst-case"), X.remainder, 2);
