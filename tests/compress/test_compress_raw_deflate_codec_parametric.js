// covers: contract dyna:compress.deflate dyna:compress.inflate -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-raw-deflate-parametric"), (u, level) => Z.deflate(u, { level }), (u) => Z.inflate(u), [1, 3, 6, 9, 10, 12]);
