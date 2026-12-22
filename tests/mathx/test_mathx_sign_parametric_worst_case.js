// covers: dyna:mathx.sign
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-sign-edges-worst-case"), X.sign, 1);
