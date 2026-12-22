// covers: dyna:mathx.log1p
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-log1p-edges-worst-case"), X.log1p, 1);
