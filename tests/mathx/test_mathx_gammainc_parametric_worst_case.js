// covers: dyna:mathx.gammainc
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-gammainc-edges-worst-case"), X.gammainc, 2);
