// covers: contract dyna:compress.lz4Compress dyna:compress.lz4Decompress -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-lz4-parametric"), (u, level) => Z.lz4Compress(u, { level }), (u) => Z.lz4Decompress(u), [1, 3, 9, 12]);
