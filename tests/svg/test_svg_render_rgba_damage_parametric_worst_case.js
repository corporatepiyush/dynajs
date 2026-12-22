// covers: dyna:svg.renderRGBA
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:svg";

const SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16"><defs><linearGradient id="g"><stop offset="0" stop-color="red"/><stop offset="1" stop-color="#00f"/></linearGradient></defs><g transform="rotate(10 8 8)"><rect x="1" y="1" width="10" height="10" fill="url(#g)"/><circle cx="8" cy="8" r="3" stroke="black" stroke-width="1"/><path d="M1 1 C 2 3, 4 5, 6 7 A 2 2 0 0 1 9 9 Z"/></g><text x="1" y="12" font-size="3">hi</text><use href="#g"/></svg>';

await damaged(suite("svg-render-rgba-damage-worst-case"), (u) => M.renderRGBA(u), SVG, { name: "renderRGBA" });
