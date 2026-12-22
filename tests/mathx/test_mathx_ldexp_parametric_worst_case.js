// covers: dyna:mathx.ldexp
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-ldexp-edges-worst-case"), X.ldexp, 2);
