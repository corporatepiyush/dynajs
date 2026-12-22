// covers: contract dyna:compress.zstd dyna:compress.unzstd -- truncated, corrupted and random streams
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { hostile, bomb } from "./codec_cases.js";

const t = suite("compress-zstd-worst-case");
bomb(t, Z.zstd, Z.unzstd);
await hostile(t, "zstd", { pack: (u) => Z.zstd(u), unpack: (u, o) => Z.unzstd(u, o), comp: Z.zstd, checked: true });
