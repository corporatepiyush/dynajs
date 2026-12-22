// covers: dyna:mathx.fmod
import { suite } from "../lib/kit.js";
import { edges } from "./edge_cases.js";
import * as X from "dyna:mathx";

await edges(suite("mathx-fmod-edges-worst-case"), X.fmod, 2);
