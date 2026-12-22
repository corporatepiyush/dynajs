// covers: dyna:mathx.rem
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-rem-edges-worst-case"), X.rem, 2);
