// covers: dyna:pdf.mergePDFs
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:pdf";

const PDF = async () => { const d = new M.PDFDocument(); try { d.addPage().drawText("hello world", 40, 40); d.addPage().drawText("second (page) \\ test", 40, 80); return await d.save(); } finally { d.close(); } };

await damaged(suite("pdf-merge-pd-fs-damage-worst-case"), (u) => M.mergePDFs([u]), await PDF(), { name: "mergePDFs" });
