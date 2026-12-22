// covers: dyna:mathx.erfc
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-erfc-edges-worst-case"), X.erfc, 1);
