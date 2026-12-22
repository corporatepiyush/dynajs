// covers: dyna:mathx.gammaincinv
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-gammaincinv-edges-worst-case"), X.gammaincinv, 2);
