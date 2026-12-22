// covers: contract dyna:compress.deflate dyna:compress.inflate -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile } from "./codec_cases.js";

const t = suite("compress-zlib-worst-case");
await hostile(t, "zlib", { pack: (u) => Z.deflate(u, { format: "zlib" }), unpack: (u, o) => Z.inflate(u, { ...o, format: "zlib" }), comp: Z.deflate, checked: true });
