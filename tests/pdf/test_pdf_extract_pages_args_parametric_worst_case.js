// covers: dyna:pdf.extractPages
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:pdf";

const PDF = async () => { const d = new M.PDFDocument(); try { d.addPage().drawText("hello world", 40, 40); d.addPage().drawText("second (page) \\ test", 40, 80); return await d.save(); } finally { d.close(); } };

await hostile(suite("pdf-extract-pages-args-worst-case"), M.extractPages, async () => [await PDF(), [1, 0]]);
