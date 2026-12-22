// covers: contract dyna:compress.brotli dyna:compress.unbrotli -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-brotli-parametric"), (u, level) => Z.brotli(u, { level }), (u) => Z.unbrotli(u), [0, 1, 5, 9, 11]);
