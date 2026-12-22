// covers: contract dyna:pdf.PDFDocument -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { PDFDocument } from "dyna:pdf";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:pdf-document-disposal");

m.fn("PDFDocument.DynResource", (t) => {
    t.it("supports close, dispose, closed, Symbol.dispose, Symbol.asyncDispose, subclassing, and parent hold", async (a) => {
        a.expect(() => PDFDocument()).toThrow(TypeError);
        const revoked = Proxy.revocable({}, {});
        revoked.revoke();
        a.expect(() => new PDFDocument(revoked.proxy)).toThrow(TypeError);

        class SubDoc extends PDFDocument {}
        const sub = new SubDoc();
        a.expect(sub instanceof SubDoc).toBe(true);
        sub.close();
        a.expect(sub.closed).toBe(true);

        let docRef;
        let pageRef;
        {
            using doc = new PDFDocument();
            docRef = doc;
            a.expect(doc.closed).toBe(false);
            const page = doc.addPage("A4");
            pageRef = page;
            a.expect(() => page.drawText("hi", {
                valueOf() {
                    doc.close();
                    return 10;
                },
            }, 10)).toThrow(TypeError);
            a.expect(doc.closed).toBe(false);
            a.expect(() => doc.addPage({
                get width() {
                    doc.dispose();
                    return 200;
                },
                height: 200,
            })).toThrow(TypeError);
            a.expect(doc.closed).toBe(false);
        }
        a.expect(docRef.closed).toBe(true);
        docRef.close();
        docRef.dispose();
        await docRef[Symbol.asyncDispose]();
        a.expect(() => docRef.pageCount).toThrow(TypeError);
        a.expect(() => docRef.addPage("A4")).toThrow(TypeError);
        a.expect(() => docRef.embedRGBA(new Uint8Array(4), 1, 1)).toThrow(TypeError);
        a.expect(() => docRef.embedJPEG(new Uint8Array(4), 1, 1)).toThrow(TypeError);
        a.expect(() => docRef.embedFont("f", new Uint8Array(4))).toThrow(TypeError);
        a.expect(() => docRef.addBookmark("b", 0)).toThrow(TypeError);
        await a.rejects(() => docRef.save(), TypeError);
        a.expect(() => pageRef.drawText("x", 0, 0)).toThrow(TypeError);
        a.expect(() => pageRef.drawLine(0, 0, 1, 1)).toThrow(TypeError);
        a.expect(() => pageRef.drawRect(0, 0, 1, 1)).toThrow(TypeError);
        a.expect(() => pageRef.drawCircle(0, 0, 1)).toThrow(TypeError);
        a.expect(() => pageRef.drawImage(0, 0, 0, 1, 1)).toThrow(TypeError);
        a.expect(() => pageRef.addLink(0, 0, 1, 1, "https://example.com")).toThrow(TypeError);
        a.expect(() => pageRef.addFormField("f", "text", 0, 0, 10, 10)).toThrow(TypeError);
        a.expect(() => Object.getOwnPropertyDescriptor(PDFDocument.prototype, "closed").get.call({})).toThrow(TypeError);

        let aRef;
        {
            await using doc = new PDFDocument();
            aRef = doc;
            a.expect(doc.closed).toBe(false);
        }
        a.expect(aRef.closed).toBe(true);
    });

    t.it("coerces dimensions/name before borrowing buffer in embedRGBA, embedJPEG, and embedFont", (a) => {
        const doc = new PDFDocument();
        try {
            const b1 = new Uint8Array(16);
            a.expect(() => doc.embedRGBA(b1, { valueOf() { b1.buffer.transfer(); return 2; } }, 2)).toThrow(TypeError);
            const b2 = new Uint8Array(16);
            a.expect(() => doc.embedJPEG(b2, { valueOf() { b2.buffer.transfer(); return 2; } }, 2)).toThrow(TypeError);
            const b3 = new Uint8Array(16);
            let coerced = false;
            a.expect(() => doc.embedFont({ toString() { coerced = true; b3.buffer.transfer(); return "f"; } }, b3)).toThrow(TypeError);
            a.expect(coerced).toBe(true);
        } finally {
            doc.close();
        }
    });

    t.it("uses native Uint8Array constructor even if globalThis.Uint8Array is tampered", async (a) => {
        const doc = new PDFDocument();
        doc.addPage("Letter");
        const origU8 = globalThis.Uint8Array;
        globalThis.Uint8Array = function () {
            throw new Error("tampered-u8");
        };
        try {
            const bytes = await doc.save();
            a.expect(bytes).toBeInstanceOf(origU8);
            a.expect(bytes.byteLength).toBeGreaterThan(0);
        } finally {
            globalThis.Uint8Array = origU8;
            doc.close();
        }
    });
});

await m.run();
