// covers: dyna:mathx.ilogb
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-ilogb-edges-worst-case"), X.ilogb, 1);
