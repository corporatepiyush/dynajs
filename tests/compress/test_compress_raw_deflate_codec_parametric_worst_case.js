// covers: contract dyna:compress.deflate dyna:compress.inflate -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-raw-deflate-worst-case");
bomb(t, Z.deflate, Z.inflate);
await hostile(t, "rawdeflate", { pack: (u) => Z.deflate(u), unpack: (u, o) => Z.inflate(u, o), comp: Z.deflate, checked: false });
