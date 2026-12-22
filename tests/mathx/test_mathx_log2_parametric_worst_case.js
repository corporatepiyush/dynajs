// covers: dyna:mathx.log2
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-log2-edges-worst-case"), X.log2, 1);
