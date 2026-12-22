// covers: contract dyna:pdf.* -- function-level spec for PDFDocument, PDFPage, PDFReader, mergePDFs, and extractPages
import { PDFDocument, PDFReader, mergePDFs, extractPages } from "dyna:pdf";
import * as image from "dyna:image";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:pdf");
const dec = new TextDecoder();

async function buildSimplePdf(texts, opts) {
    const doc = new PDFDocument(opts);
    try {
        for (const text of texts) {
            const p = doc.addPage("Letter");
            p.drawText(text, 72, 720);
        }
        return await doc.save();
    } finally {
        doc.close();
    }
}

function toArrayBuffer(u8) {
    return u8.buffer.slice(u8.byteOffset, u8.byteOffset + u8.byteLength);
}

function makeSubarray(u8, pad = 6) {
    const out = new Uint8Array(u8.length + pad * 2);
    out.set(u8, pad);
    return out.subarray(pad, pad + u8.length);
}

function makeMinimalTtf() {
    const ttf = new Uint8Array(64);
    ttf[0] = 0x00;
    ttf[1] = 0x01;
    ttf[2] = 0x00;
    ttf[3] = 0x00;
    return ttf;
}

function makeRgba4x4() {
    const rgba = new Uint8Array(4 * 4 * 4);
    rgba.fill(180);
    rgba[3] = 128;
    return rgba;
}

m.cls("PDFDocument", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs with default, null, undefined, and full PDFDocumentOptions", async (a) => {
            const d0 = new PDFDocument();
            try {
                a.expect(d0.pageCount).toBe(0);
            } finally {
                d0.close();
            }

            const dNull = new PDFDocument(null);
            try {
                a.expect(dNull.pageCount).toBe(0);
            } finally {
                dNull.close();
            }

            const dUndef = new PDFDocument(undefined);
            try {
                a.expect(dUndef.pageCount).toBe(0);
            } finally {
                dUndef.close();
            }

            const opts = {
                compress: true,
                title: "Spec Title",
                author: "Spec Author",
                subject: "Spec Subject",
                keywords: "pdf,spec,dynajs",
                creator: "Spec Creator",
                producer: "Spec Producer",
            };
            const bytes = await buildSimplePdf(["Metadata Check"], opts);
            const r = new PDFReader(bytes);
            try {
                a.expect(r.metadata).toEqual({
                    title: "Spec Title",
                    author: "Spec Author",
                    subject: "Spec Subject",
                    keywords: "pdf,spec,dynajs",
                    creator: "Spec Creator",
                    producer: "Spec Producer",
                });
            } finally {
                r.close();
            }
        });

        t.it("honors compress: true vs compress: false in output stream", async (a) => {
            const phrase = "UncompressedMarkerText_1234567890_Repeated_1234567890";
            const rawBytes = await buildSimplePdf([phrase], { compress: false });
            const cmpBytes = await buildSimplePdf([phrase], { compress: true });
            a.expect(dec.decode(rawBytes)).toContain(phrase);
            a.expect(dec.decode(cmpBytes)).toContain("/FlateDecode");
            const r = new PDFReader(cmpBytes);
            try {
                a.expect(await r.extractText(0)).toContain(phrase);
            } finally {
                r.close();
            }
        });

        t.it("rejects call without new, unknown options, non-object options, and hostile getters", (a) => {
            a.expect(() => PDFDocument()).toThrow(TypeError);
            a.expect(() => new PDFDocument({ bogus: 1 })).toThrow(TypeError);
            verify.rejectsAll(a, (bad) => new PDFDocument(bad), [42, "str", true, []], TypeError);
            const boom = new Error("doc-hostile-getter");
            a.expect(() => new PDFDocument({
                get title() {
                    throw boom;
                },
            })).toThrow({ type: Error, message: "doc-hostile-getter" });
            verify.prototypeIntegrity(a, () => {
                const d = new PDFDocument({ title: "proto" });
                d.close();
            });
        });
    });

    c.fn("pageCount", (t) => {
        t.it("tracks added pages accurately and throws after close", (a) => {
            const doc = new PDFDocument();
            try {
                a.expect(doc.pageCount).toBe(0);
                doc.addPage();
                a.expect(doc.pageCount).toBe(1);
                doc.addPage("Letter");
                a.expect(doc.pageCount).toBe(2);
            } finally {
                doc.close();
            }
            a.expect(() => doc.pageCount).toThrow(TypeError);
        });
    });

    c.fn("addPage", (t) => {
        t.it("supports default A4, presets A4/Letter/Legal, and explicit width/height objects", async (a) => {
            const doc = new PDFDocument();
            let bytes;
            try {
                doc.addPage();
                doc.addPage("A4");
                doc.addPage("Letter");
                doc.addPage("Legal");
                doc.addPage({ width: 320, height: 240 });
                doc.addPage({ width: 400 });
                doc.addPage({ height: 500 });
                doc.addPage({});
                a.expect(doc.pageCount).toBe(8);
                bytes = await doc.save();
            } finally {
                doc.close();
            }

            const r = new PDFReader(bytes);
            try {
                a.expect(r.pageCount).toBe(8);
                const expected = [
                    [595.28, 841.89],
                    [595.28, 841.89],
                    [612, 792],
                    [612, 1008],
                    [320, 240],
                    [400, 841.89],
                    [595.28, 500],
                    [595.28, 841.89],
                ];
                for (let i = 0; i < expected.length; i++) {
                    const sz = r.pageSize(i);
                    a.expect(sz.width).toBeCloseTo(expected[i][0], 1);
                    a.expect(sz.height).toBeCloseTo(expected[i][1], 1);
                }
            } finally {
                r.close();
            }
        });

        t.it("rejects invalid presets, unknown option keys, bad types, and use-after-close", (a) => {
            const doc = new PDFDocument();
            try {
                a.expect(() => doc.addPage("Tabloid")).toThrow(TypeError);
                a.expect(() => doc.addPage({ width: 100, bogus: 1 })).toThrow(TypeError);
                verify.rejectsAll(a, (bad) => doc.addPage(bad), [123, true, []], TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => doc.addPage()).toThrow(TypeError);
        });
    });

    c.fn("embedJPEG", (t) => {
        t.it("embeds JPEG from Uint8Array, ArrayBuffer, and offset subarray", async (a) => {
            const rgba = makeRgba4x4();
            const jpeg = await image.encode({ data: rgba, width: 4, height: 4, channels: 4 }, "jpeg", { quality: 85 });
            const doc = new PDFDocument();
            let bytes;
            try {
                const id0 = doc.embedJPEG(jpeg, 4, 4);
                const id1 = doc.embedJPEG(toArrayBuffer(jpeg), 4, 4);
                const id2 = doc.embedJPEG(makeSubarray(jpeg), 4, 4);
                a.expect(id0).toBe(0);
                a.expect(id1).toBe(1);
                a.expect(id2).toBe(2);
                const p = doc.addPage("Letter");
                p.drawImage(id0, 50, 500, 40, 40);
                p.drawImage(id1, 100, 500, 40, 40);
                p.drawImage(id2, 150, 500, 40, 40);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                a.expect(r.pageCount).toBe(1);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, non-byte input, zero dimensions, and use-after-close", (a) => {
            const doc = new PDFDocument();
            try {
                a.expect(() => doc.embedJPEG()).toThrow(TypeError);
                a.expect(() => doc.embedJPEG("not-bytes", 4, 4)).toThrow(TypeError);
                a.expect(() => doc.embedJPEG(new Uint8Array(8), 0, 4)).toThrow(RangeError);
                a.expect(() => doc.embedJPEG(new Uint8Array(8), 4, 0)).toThrow(RangeError);
                a.expect(() => doc.embedJPEG(new Uint8Array(0), 4, 4)).toThrow(RangeError);
            } finally {
                doc.close();
            }
            a.expect(() => doc.embedJPEG(new Uint8Array(8), 4, 4)).toThrow(TypeError);
        });
    });

    c.fn("embedRGBA", (t) => {
        t.it("embeds RGBA from Uint8Array, ArrayBuffer, and offset subarray", async (a) => {
            const rgba = makeRgba4x4();
            const doc = new PDFDocument();
            let bytes;
            try {
                const id0 = doc.embedRGBA(rgba, 4, 4);
                const id1 = doc.embedRGBA(toArrayBuffer(rgba), 4, 4);
                const id2 = doc.embedRGBA(makeSubarray(rgba), 4, 4);
                a.expect(id0).toBe(0);
                a.expect(id1).toBe(1);
                a.expect(id2).toBe(2);
                const p = doc.addPage();
                p.drawImage(id0, 10, 10, 32, 32);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                a.expect(r.pageCount).toBe(1);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, non-byte input, short buffer, dimension overflow, and use-after-close", (a) => {
            const doc = new PDFDocument();
            try {
                a.expect(() => doc.embedRGBA()).toThrow(TypeError);
                a.expect(() => doc.embedRGBA("bad", 2, 2)).toThrow(TypeError);
                a.expect(() => doc.embedRGBA(new Uint8Array(4), 4, 4)).toThrow(RangeError);
                a.expect(() => doc.embedRGBA(new Uint8Array(16), 0x80000000, 0x80000000)).toThrow(RangeError);
                a.expect(() => doc.embedRGBA(new Uint8Array(16), 0, 2)).toThrow(RangeError);
            } finally {
                doc.close();
            }
            a.expect(() => doc.embedRGBA(makeRgba4x4(), 4, 4)).toThrow(TypeError);
        });
    });

    c.fn("embedFont", (t) => {
        t.it("embeds TrueType font bytes from Uint8Array and ArrayBuffer", async (a) => {
            const ttf = makeMinimalTtf();
            const doc = new PDFDocument({ compress: false });
            let bytes;
            try {
                const f0 = doc.embedFont("CustomSans", ttf);
                const f1 = doc.embedFont("CustomMono", toArrayBuffer(ttf));
                a.expect(f0).toBeTypeOf("number");
                a.expect(f0).toBeGreaterThanOrEqual(0);
                a.expect(f1).toBeGreaterThan(f0);
                const p = doc.addPage();
                p.drawText("Font test", 72, 700, { font: "CustomSans", size: 14 });
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                a.expect(await r.extractText(0)).toContain("Font test");
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, non-byte buffer, empty buffer, and use-after-close", (a) => {
            const doc = new PDFDocument();
            try {
                a.expect(() => doc.embedFont()).toThrow(TypeError);
                a.expect(() => doc.embedFont("F")).toThrow(TypeError);
                a.expect(() => doc.embedFont("F", "not-bytes")).toThrow(TypeError);
                a.expect(() => doc.embedFont("F", new Uint8Array(0))).toThrow(RangeError);
            } finally {
                doc.close();
            }
            a.expect(() => doc.embedFont("F", makeMinimalTtf())).toThrow(TypeError);
        });
    });

    c.fn("addBookmark", (t) => {
        t.it("adds bookmarks with explicit and default y and roundtrips via PDFReader", async (a) => {
            const doc = new PDFDocument();
            let bytes;
            try {
                doc.addPage("Letter");
                doc.addPage("A4");
                doc.addBookmark("Chapter 1", 0, 750);
                doc.addBookmark("Chapter 2", 1);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                a.expect(r.bookmarks).toEqual([
                    { title: "Chapter 1", pageIndex: 0 },
                    { title: "Chapter 2", pageIndex: 1 },
                ]);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, out-of-range pageIndex, and use-after-close", (a) => {
            const doc = new PDFDocument();
            try {
                doc.addPage();
                a.expect(() => doc.addBookmark()).toThrow(TypeError);
                a.expect(() => doc.addBookmark("OnlyTitle")).toThrow(TypeError);
                a.expect(() => doc.addBookmark("BadPage", 5)).toThrow(RangeError);
            } finally {
                doc.close();
            }
            a.expect(() => doc.addBookmark("Late", 0)).toThrow(TypeError);
        });
    });

    c.fn("save", (t) => {
        t.it("emits valid PDF 1.7 bytes for empty and non-empty docs and supports repeated save", async (a) => {
            const doc = new PDFDocument();
            try {
                const emptyPdf = await doc.save();
                a.expect(emptyPdf).toBeInstanceOf(Uint8Array);
                a.expect(dec.decode(emptyPdf.subarray(0, 8))).toBe("%PDF-1.7");
                a.expect(dec.decode(emptyPdf)).toContain("%%EOF");
                const r0 = new PDFReader(emptyPdf);
                try {
                    a.expect(r0.pageCount).toBe(0);
                } finally {
                    r0.close();
                }

                doc.addPage().drawText("After First Save", 50, 700);
                const secondPdf = await doc.save();
                const r1 = new PDFReader(secondPdf);
                try {
                    a.expect(r1.pageCount).toBe(1);
                    a.expect(await r1.extractText(0)).toContain("After First Save");
                } finally {
                    r1.close();
                }
            } finally {
                doc.close();
            }
            await a.rejects(() => doc.save(), TypeError);
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent and invalidates document and child pages", async (a) => {
            const doc = new PDFDocument();
            const page = doc.addPage();
            doc.close();
            doc.close();
            a.expect(() => doc.pageCount).toThrow(TypeError);
            a.expect(() => doc.addPage()).toThrow(TypeError);
            await a.rejects(() => doc.save(), TypeError);
            a.expect(() => page.drawText("after close", 10, 10)).toThrow(TypeError);
        });
    });
});

m.cls("PDFPage", (c) => {
    c.fn("drawText", (t) => {
        t.it("renders text with default options, fonts, hex/rgb colors, rotation, and escaped characters", async (a) => {
            const doc = new PDFDocument({ compress: false });
            let bytes;
            try {
                const p = doc.addPage("Letter");
                p.drawText("Plain Default", 72, 740);
                p.drawText("Bold Hex", 72, 710, { font: "Helvetica-Bold", size: 18, color: "#1a2b3c" });
                p.drawText("Times RGB", 72, 680, { font: "Times-Roman", size: 11, color: [0.1, 0.5, 0.8] });
                p.drawText("Rotated Courier", 72, 650, { font: "Courier", size: 10, rotate: 15 });
                p.drawText("Parens (a) and Slash \\", 72, 620);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                const txt = await r.extractText(0);
                a.expect(txt).toContain("Plain Default");
                a.expect(txt).toContain("Bold Hex");
                a.expect(txt).toContain("Times RGB");
                a.expect(txt).toContain("Rotated Courier");
                a.expect(txt).toContain("Parens (a) and Slash \\");
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, unknown options, invalid color, and closed parent document", (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage();
            try {
                a.expect(() => p.drawText("hi", 10)).toThrow(TypeError);
                a.expect(() => p.drawText("hi", 10, 20, { bogus: 1 })).toThrow(TypeError);
                a.expect(() => p.drawText("hi", 10, 20, { color: "red" })).toThrow(TypeError);
                a.expect(() => p.drawText("hi", 10, 20, { color: "#fff" })).toThrow(TypeError);
                a.expect(() => p.drawText("hi", 10, 20, { color: 123 })).toThrow(TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => p.drawText("late", 0, 0)).toThrow(TypeError);
        });
    });

    c.fn("drawLine", (t) => {
        t.it("draws lines with default and explicit color/width options", async (a) => {
            const doc = new PDFDocument({ compress: false });
            let bytes;
            try {
                const p = doc.addPage();
                p.drawLine(10, 20, 200, 20);
                p.drawLine(10, 40, 200, 40, { color: "#336699", width: 2.5 });
                p.drawLine(10, 60, 200, 60, { color: [0.2, 0.4, 0.6], width: 0.75 });
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const raw = dec.decode(bytes);
            a.expect(raw).toContain("2.5000 w");
            a.expect(raw).toContain("0.7500 w");
        });

        t.it("rejects missing args, unknown options, invalid color, and closed parent", (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage();
            try {
                a.expect(() => p.drawLine(0, 0, 10)).toThrow(TypeError);
                a.expect(() => p.drawLine(0, 0, 10, 10, { bogus: 1 })).toThrow(TypeError);
                a.expect(() => p.drawLine(0, 0, 10, 10, { color: "blue" })).toThrow(TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => p.drawLine(0, 0, 10, 10)).toThrow(TypeError);
        });
    });

    c.fn("drawRect", (t) => {
        t.it("draws rectangles with default stroke, fill only, stroke only, and fill+stroke", async (a) => {
            const doc = new PDFDocument({ compress: false });
            let bytes;
            try {
                const p = doc.addPage();
                p.drawRect(10, 10, 50, 30);
                p.drawRect(70, 10, 50, 30, { fill: "#aabbcc" });
                p.drawRect(130, 10, 50, 30, { stroke: [0.1, 0.2, 0.3], lineWidth: 2 });
                p.drawRect(190, 10, 50, 30, { fill: [1, 0, 0], stroke: "#000000", lineWidth: 1.5 });
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const raw = dec.decode(bytes);
            a.expect(raw).toContain(" re ");
            const r = new PDFReader(bytes);
            try {
                a.expect(r.pageCount).toBe(1);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, unknown options, invalid colors, and closed parent", (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage();
            try {
                a.expect(() => p.drawRect(0, 0, 10)).toThrow(TypeError);
                a.expect(() => p.drawRect(0, 0, 10, 10, { bogus: 1 })).toThrow(TypeError);
                a.expect(() => p.drawRect(0, 0, 10, 10, { fill: "green" })).toThrow(TypeError);
                a.expect(() => p.drawRect(0, 0, 10, 10, { stroke: 99 })).toThrow(TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => p.drawRect(0, 0, 10, 10)).toThrow(TypeError);
        });
    });

    c.fn("drawCircle", (t) => {
        t.it("draws circles with default stroke, fill, stroke, and fill+stroke", async (a) => {
            const doc = new PDFDocument({ compress: false });
            let bytes;
            try {
                const p = doc.addPage();
                p.drawCircle(100, 100, 20);
                p.drawCircle(160, 100, 20, { fill: "#ff4422" });
                p.drawCircle(220, 100, 20, { stroke: [0.2, 0.2, 0.8], lineWidth: 2 });
                p.drawCircle(280, 100, 20, { fill: [0.5, 0.5, 0.5], stroke: "#111111", lineWidth: 1 });
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const r = new PDFReader(bytes);
            try {
                a.expect(r.pageCount).toBe(1);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, unknown options, invalid colors, and closed parent", (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage();
            try {
                a.expect(() => p.drawCircle(10, 10)).toThrow(TypeError);
                a.expect(() => p.drawCircle(10, 10, 5, { bogus: 1 })).toThrow(TypeError);
                a.expect(() => p.drawCircle(10, 10, 5, { fill: "orange" })).toThrow(TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => p.drawCircle(10, 10, 5)).toThrow(TypeError);
        });
    });

    c.fn("drawImage", (t) => {
        t.it("draws embedded image XObjects and rejects missing args or out-of-range imageId", async (a) => {
            const doc = new PDFDocument({ compress: false });
            const p = doc.addPage();
            let bytes;
            try {
                const imgId = doc.embedRGBA(makeRgba4x4(), 4, 4);
                p.drawImage(imgId, 50, 500, 64, 64);
                a.expect(() => p.drawImage(imgId, 50, 500, 64)).toThrow(TypeError);
                a.expect(() => p.drawImage(-1, 0, 0, 10, 10)).toThrow(RangeError);
                a.expect(() => p.drawImage(999, 0, 0, 10, 10)).toThrow(RangeError);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            a.expect(dec.decode(bytes)).toContain("/XObject");
            a.expect(() => p.drawImage(0, 0, 0, 10, 10)).toThrow(TypeError);
        });
    });

    c.fn("addLink", (t) => {
        t.it("adds URI link annotations and rejects missing args or closed parent", async (a) => {
            const doc = new PDFDocument({ compress: false });
            const p = doc.addPage();
            let bytes;
            try {
                p.addLink(72, 700, 150, 20, "https://example.org/docs");
                a.expect(() => p.addLink(72, 700, 150, 20)).toThrow(TypeError);
                bytes = await doc.save();
            } finally {
                doc.close();
            }
            const raw = dec.decode(bytes);
            a.expect(raw).toContain("/URI");
            a.expect(raw).toContain("https://example.org/docs");
            a.expect(() => p.addLink(0, 0, 10, 10, "https://example.org")).toThrow(TypeError);
        });
    });

    c.fn("addFormField", (t) => {
        t.it("adds text and checkbox AcroForm fields with and without options", async (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage("Letter");
            let bytes;
            try {
                p.addFormField("fullName", "text", 72, 540, 200, 24, { value: "Ada Lovelace" });
                p.addFormField("notes", "text", 72, 500, 200, 20);
                p.addFormField("agree", "checkbox", 72, 460, 16, 16, { checked: true });
                p.addFormField("decline", "checkbox", 100, 460, 16, 16, { checked: false });
                p.addFormField("defaultCb", "checkbox", 130, 460, 16, 16);
                bytes = await doc.save();
            } finally {
                doc.close();
            }

            const r = new PDFReader(bytes);
            try {
                a.expect(r.fields).toEqual([
                    { name: "fullName", type: "text", value: "Ada Lovelace", checked: false },
                    { name: "notes", type: "text", value: "", checked: false },
                    { name: "agree", type: "checkbox", value: "Yes", checked: true },
                    { name: "decline", type: "checkbox", value: "Off", checked: false },
                    { name: "defaultCb", type: "checkbox", value: "Off", checked: false },
                ]);
            } finally {
                r.close();
            }
        });

        t.it("rejects missing args, unknown field type, unknown option keys, and closed parent", (a) => {
            const doc = new PDFDocument();
            const p = doc.addPage();
            try {
                a.expect(() => p.addFormField("x", "text", 0, 0, 10)).toThrow(TypeError);
                a.expect(() => p.addFormField("x", "radio", 0, 0, 10, 10)).toThrow(TypeError);
                a.expect(() => p.addFormField("x", "", 0, 0, 10, 10)).toThrow(TypeError);
                a.expect(() => p.addFormField("x", "text", 0, 0, 10, 10, { bogus: 1 })).toThrow(TypeError);
            } finally {
                doc.close();
            }
            a.expect(() => p.addFormField("x", "text", 0, 0, 10, 10)).toThrow(TypeError);
        });
    });
});

m.cls("PDFReader", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts Uint8Array, ArrayBuffer, and offset subarray", async (a) => {
            const bytes = await buildSimplePdf(["Alpha", "Beta"]);
            const r1 = new PDFReader(bytes);
            try {
                a.expect(r1.pageCount).toBe(2);
            } finally {
                r1.close();
            }

            const r2 = new PDFReader(toArrayBuffer(bytes));
            try {
                a.expect(r2.pageCount).toBe(2);
            } finally {
                r2.close();
            }

            const r3 = new PDFReader(makeSubarray(bytes, 11));
            try {
                a.expect(r3.pageCount).toBe(2);
            } finally {
                r3.close();
            }
        });

        t.it("rejects call without new, wrong arg types, and malformed PDF inputs", async (a) => {
            const bytes = await buildSimplePdf(["Ok"]);
            a.expect(() => PDFReader(bytes)).toThrow(TypeError);
            a.expect(() => new PDFReader()).toThrow(TypeError);
            verify.rejectsAll(a, (bad) => new PDFReader(bad), ["not-bytes", 123, {}, null, undefined], TypeError);

            const enc = new TextEncoder();
            const malformed = [
                new Uint8Array(0),
                new Uint8Array([1, 2, 3, 4]),
                new Uint8Array([0, 0, 0, 0, 0, 0, 0, 0]),
                enc.encode("NOT A PDF FILE AT ALL"),
                enc.encode("%PD"),
                new ArrayBuffer(0),
            ];
            verify.rejectsAll(a, (bad) => new PDFReader(bad), malformed, SyntaxError);

            const trunc = new PDFReader(bytes.subarray(0, 20));
            try {
                a.expect(trunc.pageCount).toBe(0);
            } finally {
                trunc.close();
            }
        });
    });

    c.fn("pageCount", (t) => {
        t.it("reports exact page count and throws after close", async (a) => {
            const r = new PDFReader(await buildSimplePdf(["P0", "P1", "P2"]));
            try {
                a.expect(r.pageCount).toBe(3);
            } finally {
                r.close();
            }
            a.expect(() => r.pageCount).toThrow(TypeError);
        });
    });

    c.fn("metadata", (t) => {
        t.it("returns default producer when unset, overrides when set, and throws after close", async (a) => {
            const rEmpty = new PDFReader(await buildSimplePdf(["NoMeta"]));
            try {
                a.expect(rEmpty.metadata).toEqual({ producer: "DynaJS PDF" });
            } finally {
                rEmpty.close();
            }

            const rPart = new PDFReader(await buildSimplePdf(["PartMeta"], { title: "Only Title", author: "Only Author" }));
            try {
                a.expect(rPart.metadata).toEqual({ title: "Only Title", author: "Only Author", producer: "DynaJS PDF" });
            } finally {
                rPart.close();
            }
            a.expect(() => rPart.metadata).toThrow(TypeError);
        });
    });

    c.fn("bookmarks", (t) => {
        t.it("returns empty array when absent and throws after close", async (a) => {
            const r = new PDFReader(await buildSimplePdf(["NoBookmarks"]));
            try {
                a.expect(r.bookmarks).toEqual([]);
            } finally {
                r.close();
            }
            a.expect(() => r.bookmarks).toThrow(TypeError);
        });
    });

    c.fn("fields", (t) => {
        t.it("returns empty array when absent and throws after close", async (a) => {
            const r = new PDFReader(await buildSimplePdf(["NoFields"]));
            try {
                a.expect(r.fields).toEqual([]);
            } finally {
                r.close();
            }
            a.expect(() => r.fields).toThrow(TypeError);
        });
    });

    c.fn("pageSize", (t) => {
        t.it("returns page dimensions and rejects missing, out-of-range, or closed calls", async (a) => {
            const doc = new PDFDocument();
            let bytes;
            try {
                doc.addPage({ width: 250, height: 350 });
                bytes = await doc.save();
            } finally {
                doc.close();
            }

            const r = new PDFReader(bytes);
            try {
                const sz = r.pageSize(0);
                a.expect(sz.width).toBeCloseTo(250, 1);
                a.expect(sz.height).toBeCloseTo(350, 1);
                a.expect(() => r.pageSize()).toThrow(TypeError);
                a.expect(() => r.pageSize(1)).toThrow(RangeError);
                a.expect(() => r.pageSize(99)).toThrow(RangeError);
            } finally {
                r.close();
            }
            a.expect(() => r.pageSize(0)).toThrow(TypeError);
        });
    });

    c.fn("extractText", (t) => {
        t.it("extracts single-page string and all-pages array, and roundtrips random ASCII strings", async (a) => {
            const r = new PDFReader(await buildSimplePdf(["First Page", "Second Page"]));
            try {
                a.expect(await r.extractText(0)).toContain("First Page");
                a.expect(await r.extractText(1)).toContain("Second Page");
                const all = await r.extractText();
                a.expect(all).toHaveLength(2);
                a.expect(all[0]).toContain("First Page");
                a.expect(all[1]).toContain("Second Page");
                await a.rejects(() => r.extractText(2), RangeError);
            } finally {
                r.close();
            }
            await a.rejects(() => r.extractText(), TypeError);
            await a.rejects(() => r.extractText(0), TypeError);

            let s = 7101;
            const nextU32 = () => { s = (Math.imul(s, 1664525) + 1013904223) >>> 0; return s; };
            for (let i = 0; i < 25; i++) {
                const len = 1 + (nextU32() % 32);
                let text = "";
                for (let j = 0; j < len; j++) text += String.fromCharCode(33 + (nextU32() % 94));
                const pdfBytes = await buildSimplePdf([text]);
                const reader = new PDFReader(pdfBytes);
                try {
                    const decoded = await reader.extractText(0);
                    a.expect(decoded.includes(text)).toBe(true);
                } finally {
                    reader.close();
                }
            }
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent and invalidates all reader properties and methods", async (a) => {
            const r = new PDFReader(await buildSimplePdf(["CloseTest"]));
            r.close();
            r.close();
            a.expect(() => r.pageCount).toThrow(TypeError);
            a.expect(() => r.metadata).toThrow(TypeError);
            a.expect(() => r.bookmarks).toThrow(TypeError);
            a.expect(() => r.fields).toThrow(TypeError);
            a.expect(() => r.pageSize(0)).toThrow(TypeError);
            await a.rejects(() => r.extractText(), TypeError);
        });
    });
});

m.fn("mergePDFs", (t) => {
    t.it("merges multiple PDFs from Uint8Array, ArrayBuffer, and offset subarray preserving pages and text", async (a) => {
        const b1 = await buildSimplePdf(["Doc1-P0"]);
        const b2 = await buildSimplePdf(["Doc2-P0", "Doc2-P1"]);
        const b3 = await buildSimplePdf(["Doc3-P0"]);
        const merged = await mergePDFs([b1, toArrayBuffer(b2), makeSubarray(b3)]);
        a.expect(merged).toBeInstanceOf(Uint8Array);
        const r = new PDFReader(merged);
        try {
            a.expect(r.pageCount).toBe(4);
            a.expect(await r.extractText(0)).toContain("Doc1-P0");
            a.expect(await r.extractText(1)).toContain("Doc2-P0");
            a.expect(await r.extractText(2)).toContain("Doc2-P1");
            a.expect(await r.extractText(3)).toContain("Doc3-P0");
        } finally {
            r.close();
        }
    });

    t.it("rejects non-array, empty array, non-byte elements, and corrupt documents", async (a) => {
        await a.rejects(() => mergePDFs(), TypeError);
        for (const bad of ["not-array", 123, {}, null])
            await a.rejects(() => mergePDFs(bad), TypeError);
        await a.rejects(() => mergePDFs([]), RangeError);
        await a.rejects(() => mergePDFs(["not-bytes"]), TypeError);
        for (const bad of [
            new Uint8Array(0),
            new Uint8Array([1, 2, 3, 4]),
            new TextEncoder().encode("corrupt"),
        ])
            await a.rejects(() => mergePDFs([bad]), SyntaxError);
    });
});

m.fn("extractPages", (t) => {
    t.it("extracts subsets, reordered pages, and duplicate indices from Uint8Array and ArrayBuffer", async (a) => {
        const src = await buildSimplePdf(["PageZero", "PageOne", "PageTwo"]);
        const out = await extractPages(toArrayBuffer(src), [2, 0, 2]);
        a.expect(out).toBeInstanceOf(Uint8Array);
        const r = new PDFReader(out);
        try {
            a.expect(r.pageCount).toBe(3);
            a.expect(await r.extractText(0)).toContain("PageTwo");
            a.expect(await r.extractText(1)).toContain("PageZero");
            a.expect(await r.extractText(2)).toContain("PageTwo");
        } finally {
            r.close();
        }
    });

    t.it("rejects bad arguments, empty indices, out-of-range indices, and corrupt PDF bytes", async (a) => {
        const src = await buildSimplePdf(["OnlyPage"]);
        await a.rejects(() => extractPages(), TypeError);
        await a.rejects(() => extractPages(src), TypeError);
        await a.rejects(() => extractPages(src, "not-array"), TypeError);
        await a.rejects(() => extractPages("not-bytes", [0]), TypeError);
        await a.rejects(() => extractPages(src, []), RangeError);
        await a.rejects(() => extractPages(src, [1]), RangeError);
        await a.rejects(() => extractPages(src, [99]), RangeError);
        await a.rejects(() => extractPages(new Uint8Array([1, 2, 3, 4]), [0]), RangeError);
    });
});

await m.run();
