// covers: dyna:mathx.besselj
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-besselj-edges-worst-case"), X.besselj, 2);
