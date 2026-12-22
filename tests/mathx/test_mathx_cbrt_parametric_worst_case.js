// covers: dyna:mathx.cbrt
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-cbrt-edges-worst-case"), X.cbrt, 1);
