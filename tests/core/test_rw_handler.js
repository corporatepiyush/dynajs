// covers: c:src/modules/libc/libc-os.c
import { sections } from "../lib/kit.js";
import * as sys from "dyna:sys";
import * as posix from "dyna:posix";

function assert(actual, expected, message) {
    if (arguments.length == 1)
        expected = true;

    if (Object.is(actual, expected))
        return;

    if (actual !== null && expected !== null
    &&  typeof actual == 'object' && typeof expected == 'object'
    &&  actual.toString() === expected.toString())
        return;

    throw Error("assertion failed: got |" + actual + "|" +
                ", expected |" + expected + "|" +
                (message ? " (" + message + ")" : ""));
}

function handle_read(fd_r, fd_w, i)
{
    var buf = new Uint32Array(1);
    var val, len;
    len = posix.read(fd_r, buf.buffer, 0, 4);
    posix.setReadHandler(fd_r, null);
    val = buf[0];
    assert(val, i);
}

function handle_write(fd_r, fd_w, i)
{
    var buf = new Uint32Array(1);
    buf[0] = i;
    posix.write(fd_w, buf.buffer, 0, 4);
    posix.setWriteHandler(fd_w, null);
}

function test_rw_handlers(n)
{
    var tab, fd_r, fd_w, i;
    tab = [];
    for(i = 0; i < n; i++) {
        tab[i] = posix.pipe();
        fd_r = tab[i][0];
        fd_w = tab[i][1];
        posix.setReadHandler(fd_r, handle_read.bind(null, fd_r, fd_w, i));
    }
    for(i = n - 1; i >= 0; i--) {
        fd_r = tab[i][0];
        fd_w = tab[i][1];
        posix.setWriteHandler(fd_w, handle_write.bind(null, fd_r, fd_w, i));
    }
}


function test_close_no_spin()
{
    var tab = posix.pipe();
    var r = tab[0], w = tab[1];
    var staleCount = 0;

    posix.setReadHandler(r, function() { staleCount++; });
    posix.close(r);

    return new Promise(function(resolve, reject) {
        setTimeout(resolve, 250);
    }).then(function() {
        assert(staleCount, 0,
               "stale read callback fired after posix.close (POLLNVAL spin)");
    });
}

function test_fd_reuse()
{
    var tab = posix.pipe();
    var r = tab[0], w = tab[1];
    var oldCount = 0;

    posix.setReadHandler(r, function() { oldCount++; });
    posix.close(r);

    var tab2 = posix.pipe();
    var r2 = tab2[0], w2 = tab2[1];
    assert(r2, r, "expected new pipe read fd to reuse the closed fd number");

    var buf = new Uint32Array(1);
    buf[0] = 7;
    posix.write(w2, buf.buffer, 0, 4);

    return new Promise(function(resolve, reject) {
        setTimeout(resolve, 100);
    }).then(function() {
        assert(oldCount, 0, "stale callback fired on the reused (foreign) fd");
    });
}

const S = sections("test_rw_handler");
S.section("read and write handlers on 100 pipes deliver every value", () => test_rw_handlers(100));
try {
    await S.section("a read handler never fires after posix.close (no POLLNVAL spin)", () => test_close_no_spin());
    await S.section("a reused fd number does not inherit the closed fd's callback", () => test_fd_reuse());
    print("test_rw_handler: P0-3 regression OK");
} catch (e) { print("test_rw_handler: P0-3 FAILED:", e, e && e.stack); sys.exit(1); }
S.end();
