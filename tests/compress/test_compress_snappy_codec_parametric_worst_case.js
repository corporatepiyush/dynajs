// covers: contract dyna:compress.snappy dyna:compress.unsnappy -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-snappy-worst-case");
bomb(t, Z.snappy, Z.unsnappy);
await hostile(t, "snappy", { pack: (u) => Z.snappy(u), unpack: (u, o) => Z.unsnappy(u, o), comp: Z.snappy, checked: false });
