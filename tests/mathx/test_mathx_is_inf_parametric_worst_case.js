// covers: dyna:mathx.isInf
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-is-inf-edges-worst-case"), X.isInf, 1);
