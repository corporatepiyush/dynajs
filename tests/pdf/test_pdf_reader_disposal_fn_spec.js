// covers: contract dyna:pdf.PDFReader -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { PDFDocument, PDFReader } from "dyna:pdf";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:pdf-reader-disposal");

m.fn("PDFReader.DynResource", (t) => {
    t.it("supports close, dispose, closed, Symbol.dispose, Symbol.asyncDispose, subclassing, and dyn_res_hold", async (a) => {
        const doc = new PDFDocument();
        doc.addPage("A4").drawText("hello", 50, 700);
        const bytes = await doc.save();
        doc.close();

        a.expect(() => PDFReader(bytes)).toThrow(TypeError);

        class SubReader extends PDFReader {}
        const sub = new SubReader(bytes);
        a.expect(sub instanceof SubReader).toBe(true);
        sub.close();
        a.expect(sub.closed).toBe(true);

        let rRef;
        {
            using r = new PDFReader(bytes);
            rRef = r;
            a.expect(r.closed).toBe(false);
            a.expect(() => r.pageSize({
                valueOf() {
                    r.close();
                    return 0;
                },
            })).toThrow(TypeError);
            a.expect(r.closed).toBe(false);
        }
        a.expect(rRef.closed).toBe(true);
        rRef.close();
        rRef.dispose();
        await rRef[Symbol.asyncDispose]();
        a.expect(() => rRef.pageCount).toThrow(TypeError);
        a.expect(() => rRef.metadata).toThrow(TypeError);
        a.expect(() => rRef.bookmarks).toThrow(TypeError);
        a.expect(() => rRef.fields).toThrow(TypeError);
        a.expect(() => rRef.pageSize(0)).toThrow(TypeError);
        await a.rejects(() => rRef.extractText(), TypeError);
        a.expect(() => Object.getOwnPropertyDescriptor(PDFReader.prototype, "closed").get.call({})).toThrow(TypeError);

        let arRef;
        {
            await using r = new PDFReader(bytes);
            arRef = r;
            a.expect(r.closed).toBe(false);
        }
        a.expect(arRef.closed).toBe(true);
    });
});

await m.run();
