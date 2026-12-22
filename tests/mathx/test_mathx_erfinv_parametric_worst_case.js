// covers: dyna:mathx.erfinv
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-erfinv-edges-worst-case"), X.erfinv, 1);
