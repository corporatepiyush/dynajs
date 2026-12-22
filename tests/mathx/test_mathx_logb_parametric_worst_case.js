// covers: dyna:mathx.logb
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-logb-edges-worst-case"), X.logb, 1);
