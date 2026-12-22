// covers: dyna:mathx.airy
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-airy-edges-worst-case"), X.airy, 1);
