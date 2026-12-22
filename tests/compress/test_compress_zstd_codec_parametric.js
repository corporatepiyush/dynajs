// covers: contract dyna:compress.zstd dyna:compress.unzstd -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-zstd-parametric"), (u, level) => Z.zstd(u, { level }), (u) => Z.unzstd(u), [1, 3, 9, 19, 22]);
