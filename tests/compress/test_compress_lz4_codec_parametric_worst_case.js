// covers: contract dyna:compress.lz4Compress dyna:compress.lz4Decompress -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile } from "./codec_cases.js";

const t = suite("compress-lz4-worst-case");
await hostile(t, "lz4", { pack: (u) => Z.lz4Compress(u), unpack: (u, o) => Z.lz4Decompress(u, o), comp: Z.lz4Compress, checked: false });
