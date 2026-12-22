// covers: dyna:mathx.expm1
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-expm1-edges-worst-case"), X.expm1, 1);
