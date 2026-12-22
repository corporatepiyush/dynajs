// covers: dyna:mathx.modf
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-modf-edges-worst-case"), X.modf, 1);
