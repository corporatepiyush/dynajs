// covers: dyna:mathx.betaln
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-betaln-edges-worst-case"), X.betaln, 2);
