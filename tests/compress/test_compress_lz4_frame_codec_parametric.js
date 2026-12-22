// covers: contract dyna:compress.lz4Frame dyna:compress.lz4Unframe -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-lz4-frame-parametric"), (u, level) => Z.lz4Frame(u, { level }), (u) => Z.lz4Unframe(u), [1, 9]);
