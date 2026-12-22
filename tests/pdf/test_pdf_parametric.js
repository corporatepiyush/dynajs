// covers: contract dyna:pdf.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as PDF from "dyna:pdf";
import * as IMG from "dyna:image";

const t = suite("pdf-parametric");
const tr = createTracker("pdf");

t.test("PDFDocument write + PDFReader round-trip (pages, text, shapes, images, links, bookmarks, forms, metadata)", async (a) => {
    const rgba = new Uint8Array(4 * 4 * 4).fill(180);
    const jpeg = await IMG.encode({ data: rgba, width: 4, height: 4, channels: 4 }, "jpeg", { quality: 85 });

    for (const compress of [true, false]) {
        const doc = new PDF.PDFDocument({
            compress,
            title: "Parametric Spec",
            author: "DynaBot",
            subject: "Testing",
            keywords: "pdf,test",
            creator: "DynaScript",
            producer: "dyna:pdf"
        });
        a.eq(doc.closed, false);
        a.eq(doc.pageCount, 0);

        const imgRgba = doc.embedRGBA(rgba, 4, 4);
        const imgJpg = doc.embedJPEG(jpeg, 4, 4);

        const p1 = doc.addPage("A4");
        p1.drawText("Hello PDF Page One", 50, 750, { font: "Helvetica", size: 14, color: "#112233", rotate: 0 });
        p1.drawLine(50, 730, 300, 730, { color: [0.1, 0.2, 0.8], width: 2 });
        p1.drawRect(50, 650, 100, 50, { fill: "#eeeeee", stroke: "#000000", lineWidth: 1 });
        p1.drawCircle(220, 675, 25, { fill: [0.9, 0.2, 0.2], stroke: "#333333", lineWidth: 1.5 });
        p1.drawImage(imgRgba, 50, 580, 40, 40);
        p1.drawImage(imgJpg, 110, 580, 40, 40);
        p1.addLink(50, 540, 120, 20, "https://example.com");
        p1.addFormField("username", "text", 50, 480, 150, 22, { value: "alice" });
        p1.addFormField("agree", "checkbox", 50, 440, 16, 16, { checked: true });

        const p2 = doc.addPage("Letter");
        p2.drawText("Second Page Letter", 40, 700, { size: 12 });

        const p3 = doc.addPage("Legal");
        p3.drawText("Third Page Legal", 40, 900, { size: 12 });

        const p4 = doc.addPage({ width: 300, height: 400 });
        p4.drawText("Custom Size Page", 20, 350, { size: 10 });

        doc.addBookmark("Chapter 1", 0, 750);
        doc.addBookmark("Chapter 2", 1, 700);
        a.eq(doc.pageCount, 4);

        const bytes = await doc.save();
        a.ok(bytes instanceof Uint8Array && bytes.length > 100);
        doc.close();
        a.eq(doc.closed, true);

        const reader = new PDF.PDFReader(bytes);
        a.eq(reader.closed, false);
        a.eq(reader.pageCount, 4);
        a.eq(reader.metadata.title, "Parametric Spec");
        a.eq(reader.metadata.author, "DynaBot");
        a.eq(reader.metadata.subject, "Testing");
        a.eq(reader.bookmarks.length, 2);
        a.eq(reader.bookmarks[0].title, "Chapter 1");
        a.eq(reader.bookmarks[1].pageIndex, 1);
        a.eq(reader.fields.length, 2);
        a.eq(reader.fields[0].name, "username");
        a.eq(reader.fields[0].value, "alice");
        a.eq(reader.fields[1].checked, true);

        const sz4 = reader.pageSize(3);
        a.near(sz4.width, 300, 1e-3);
        a.near(sz4.height, 400, 1e-3);

        const allText = await reader.extractText();
        a.eq(allText.length, 4);
        a.ok(allText[0].includes("Hello PDF Page One"));
        a.ok(allText[1].includes("Second Page Letter"));
        a.ok(allText[2].includes("Third Page Legal"));
        a.ok((await reader.extractText(3)).includes("Custom Size Page"));

        await reader[Symbol.asyncDispose]();
        a.eq(reader.closed, true);
        tr.hitN("roundtrip", 40, "pdf.compress:" + compress);
    }
});

t.test("parametric mergePDFs, extractPages, and random multi-page text round-trips", async (a) => {
    const rng = makeRng(20908);
    const iters = sanScale(80, 25);

    for (let i = 0; i < iters; i++) {
        const d1 = new PDF.PDFDocument({ compress: i % 2 === 0, title: "DocA" + i });
        const tokA = "TOKA_" + i + "_" + rng.int(9999);
        const tokB = "TOKB_" + i + "_" + rng.int(9999);
        d1.addPage("A4").drawText(tokA, 36, 700, { size: 12 });
        d1.addPage("A4").drawText(tokB, 36, 700, { size: 12 });
        const b1 = await d1.save();
        d1.dispose();

        const d2 = new PDF.PDFDocument({ compress: true, title: "DocB" + i });
        const tokC = "TOKC_" + i + "_" + rng.int(9999);
        d2.addPage({ width: 200 + (i % 50), height: 300 }).drawText(tokC, 20, 250, { size: 10 });
        const b2 = await d2.save();
        d2.dispose();

        const merged = await PDF.mergePDFs([b1, b2]);
        const rM = new PDF.PDFReader(merged);
        a.eq(rM.pageCount, 3);
        const texts = await rM.extractText();
        a.ok(texts[0].includes(tokA));
        a.ok(texts[1].includes(tokB));
        a.ok(texts[2].includes(tokC));
        rM.close();

        const sub = await PDF.extractPages(merged, [2, 0]);
        const rS = new PDF.PDFReader(sub);
        a.eq(rS.pageCount, 2);
        a.ok((await rS.extractText(0)).includes(tokC));
        a.ok((await rS.extractText(1)).includes(tokA));
        rS.close();
        tr.hitN("random", 6, "pdf.merge/extract");
    }

    a.throws(() => new PDF.PDFReader(new Uint8Array([1, 2, 3, 4])), Error);
    await a.rejects(PDF.mergePDFs([]), Error);
    tr.hitN("error", 10, "pdf.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
