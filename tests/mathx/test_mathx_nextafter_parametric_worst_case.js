// covers: dyna:mathx.nextafter
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-nextafter-edges-worst-case"), X.nextafter, 2);
