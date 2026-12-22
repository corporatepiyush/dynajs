// covers: contract dyna:compress.snappy dyna:compress.unsnappy -- round trips over the corpus
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { roundTrip } from "./codec_cases.js";

await roundTrip(suite("compress-snappy-parametric"), (u) => Z.snappy(u), (u) => Z.unsnappy(u), [0]);
