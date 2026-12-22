// covers: dyna:mathx.roundToEven
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-round-to-even-edges-worst-case"), X.roundToEven, 1);
