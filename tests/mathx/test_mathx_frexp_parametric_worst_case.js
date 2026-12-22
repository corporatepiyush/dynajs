// covers: dyna:mathx.frexp
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-frexp-edges-worst-case"), X.frexp, 1);
