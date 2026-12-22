// covers: contract dyna:compress.brotli dyna:compress.unbrotli -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-brotli-worst-case");
bomb(t, Z.brotli, Z.unbrotli);
await hostile(t, "brotli", { pack: (u) => Z.brotli(u), unpack: (u, o) => Z.unbrotli(u, o), comp: Z.brotli, checked: false });
