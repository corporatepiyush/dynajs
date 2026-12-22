// covers: dyna:mathx.isNaN
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-is-na-n-edges-worst-case"), X.isNaN, 1);
