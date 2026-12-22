// covers: dyna:mathx.legendreP
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-legendre-p-edges-worst-case"), X.legendreP, 2);
