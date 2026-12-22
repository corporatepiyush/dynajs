// covers: dyna:mathx.nextpow2
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-nextpow2-edges-worst-case"), X.nextpow2, 1);
