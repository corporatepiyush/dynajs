// covers: dyna:mathx.hypot
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-hypot-edges-worst-case"), X.hypot, 2);
