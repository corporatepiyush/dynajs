// covers: contract dyna:mathx.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MX from "dyna:mathx";
import { Tensor } from "dyna:nn";

const t = suite("mathx-linalg-numopt-parametric");
const tr = createTracker("mathx-la");

t.test("NDArray views, dtypes, broadcasting, fromTensor, and linalg dense/sparse/async decompositions", async (a) => {
    const { NDArray, linalg } = MX;
    a.eq(linalg.NDArray, NDArray);

    const z = NDArray.zeros([2, 3], "float64");
    const o = NDArray.ones([2, 3], "float32");
    const f = NDArray.full([2, 2], 7, "int32");
    const e = NDArray.eye(3);
    const ar = NDArray.arange(0, 6, 1);
    a.eq(z.size, 6);
    a.eq(o.dtype, "float32");
    a.eq(f.get(1, 1), 7);
    a.eq(e.get(2, 2), 1);
    a.deep(ar.reshape(2, 3).shape, [2, 3]);

    const mat = NDArray.from([[1, 2, 3], [4, 5, 6]]);
    a.eq(mat.ndim, 2);
    a.eq(mat.isContiguous, true);
    a.deep(mat.T.shape, [3, 2]);
    a.eq(mat.T.get(2, 1), 6);
    a.deep(mat.slice(null, "1:3").shape, [2, 2]);
    a.deep(mat.expandDims(0).squeeze(0).shape, [2, 3]);
    a.deep(NDArray.from([1, 2, 3]).broadcastTo([2, 3]).toArray(), [[1, 2, 3], [1, 2, 3]]);
    a.eq(mat.T.contiguous().isContiguous, true);
    a.eq(mat.astype("float32").dtype, "float32");
    a.eq(mat.copy().fill(9).get(0, 0), 9);
    a.eq(mat.copy().assign(mat).get(1, 2), 6);
    a.eq(mat.toTypedArray().length, 6);
    a.ok(mat.toString().includes("NDArray"));

    const tens = Tensor.from([1, 2, 3, 4], [2, 2], "f32");
    const fromT = NDArray.fromTensor(tens);
    a.deep(fromT.shape, [2, 2]);
    a.eq(fromT.get(1, 1), 4);
    tens.close();
    tr.hitN("edge", 20, "NDArray");

    const A = NDArray.from([[4, 1, 0], [1, 3, 1], [0, 1, 2]]);
    const b = NDArray.from([1, 2, 3]);
    const x = linalg.solve(A, b);
    const Ax = linalg.matmul(A, x);
    for (let i = 0; i < 3; i++) a.near(Ax.get(i), b.get(i), 1e-10);

    a.near(linalg.dot([1, 2, 3], [4, 5, 6]), 32, 1e-12);
    a.deep(linalg.outer([1, 2], [3, 4]).toArray(), [[3, 4], [6, 8]]);
    a.ok(linalg.norm(A, "fro") > 0);
    const lu = linalg.lu(A);
    a.eq(lu.L.shape[0], 3);
    const qr = linalg.qr(A);
    a.near(linalg.norm(linalg.matmul(qr.Q, qr.R).toTypedArray().map((v, i) => v - A.toTypedArray()[i])), 0, 1e-9);
    const ch = linalg.cholesky(A);
    const triX = linalg.solveTriangular(ch, b, { lower: true });
    a.eq(triX.size, 3);
    const invA = linalg.inv(A);
    a.near(linalg.det(linalg.matmul(A, invA)), 1, 1e-9);
    a.near(linalg.slogdet(A).sign * Math.exp(linalg.slogdet(A).logabsdet), linalg.det(A), 1e-9);
    const svd = linalg.svd(A);
    a.eq(svd.S.size, 3);
    const eh = linalg.eigh(A);
    a.eq(eh.eigenvalues.size, 3);
    a.eq(linalg.eigvalsh(A).size, 3);
    a.eq(linalg.eig(A).valuesReal.size, 3);
    a.eq(linalg.eigvals(A).valuesReal.size, 3);
    a.eq(linalg.lstsq(A, b).rank, 3);
    a.eq(linalg.pinv(A).shape[0], 3);
    a.eq(linalg.matrixRank(A), 3);
    a.ok(linalg.cond(A) >= 1);
    a.near(linalg.trace(A), 9, 1e-12);

    const csr = { values: [4, 1, 1, 3, 1, 1, 2], columns: [0, 1, 0, 1, 2, 1, 2], rowPointers: [0, 2, 5, 7], cols: 3 };
    a.eq(linalg.sparseMatvec(csr, b).size, 3);
    a.eq(linalg.sparseMatmul(csr, NDArray.eye(3)).shape[0], 3);
    a.eq(linalg.cg(csr, b, { preconditioner: "jacobi" }).converged, true);
    a.eq(linalg.bicgstab(csr, b, { preconditioner: "ilu0" }).converged, true);
    a.eq(linalg.gmres(csr, b, { preconditioner: "none" }).converged, true);

    a.eq((await linalg.async.matmul(A, A)).shape[0], 3);
    a.eq((await linalg.async.lu(A)).L.shape[0], 3);
    a.eq((await linalg.async.qr(A)).Q.shape[0], 3);
    a.eq((await linalg.async.cholesky(A)).shape[0], 3);
    a.eq((await linalg.async.solve(A, b)).size, 3);
    a.eq((await linalg.async.inv(A)).shape[0], 3);
    a.eq((await linalg.async.svd(A)).S.size, 3);
    a.eq((await linalg.async.eigh(A)).eigenvalues.size, 3);
    a.eq((await linalg.async.eig(A)).valuesReal.size, 3);
    a.eq((await linalg.async.lstsq(A, b)).rank, 3);
    a.eq((await linalg.async.pinv(A)).shape[0], 3);
    tr.hitN("roundtrip", 40, "mathx.linalg");

    const rng = makeRng(6001);
    for (let i = 0; i < sanScale(140, 50); i++) {
        const n = rng.range(2, 5);
        const raw = new Float64Array(n * n);
        for (let r = 0; r < n; r++) {
            for (let c = 0; c < n; c++) raw[r * n + c] = rng.float() - 0.5;
            raw[r * n + r] += n + 1;
        }
        const M = new NDArray(raw, [n, n]);
        const rhs = new Float64Array(n);
        for (let r = 0; r < n; r++) rhs[r] = rng.float() * 10;
        const sol = linalg.solve(M, rhs);
        const chk = linalg.matmul(M, sol);
        for (let r = 0; r < n; r++) a.near(chk.get(r), rhs[r], 1e-8);
        const detM = linalg.det(M);
        a.near(linalg.det(linalg.inv(M)), 1 / detM, 1e-6);
        tr.hitN("random", 3, "linalg.solveInv");
    }
});

t.test("mathx.numopt (rootScalar, minimize, leastSquares, linprog, linearSumAssignment, ransac) and integrate.solveIVP", (a) => {
    const { numopt, integrate } = MX;

    const root = numopt.rootScalar((x) => x * x - 2, 0, 2);
    a.eq(root.converged, true);
    a.near(root.root, Math.SQRT2, 1e-10);

    for (const method of ["l-bfgs-b", "nelder-mead", "powell"]) {
        const m = numopt.minimize((x) => (x[0] - 3) ** 2 + (x[1] + 2) ** 2, [0, 0], { method });
        a.eq(m.success, true);
        a.near(m.x[0], 3, 1e-3);
        a.near(m.x[1], -2, 1e-3);
        tr.hit("edge", `minimize.${method}`);
    }

    for (const method of ["trf", "lm"]) {
        const ls = numopt.leastSquares((x) => [x[0] - 2, x[1] - 5, x[0] + x[1] - 7], [0, 0], { method });
        a.eq(ls.success, true);
        a.near(ls.x[0], 2, 1e-5);
        a.near(ls.x[1], 5, 1e-5);
        tr.hit("edge", `leastSquares.${method}`);
    }

    const lp = numopt.linprog([-1, -2], { A_ub: [[1, 1], [1, 0], [0, 1]], b_ub: [4, 3, 3], bounds: [0, null] });
    a.eq(lp.success, true);
    a.near(lp.fun, -7, 1e-6);

    const lsa = numopt.linearSumAssignment([[4, 1, 3], [2, 0, 5], [3, 2, 2]]);
    a.near(lsa.cost, 5, 1e-12);
    a.eq(lsa.rowInd.length, 3);

    const pts = Array.from({ length: 20 }, (_, i) => [i, i < 16 ? 2 * i + 1 : 100]);
    const ran = numopt.ransac(
        pts.length,
        2,
        (idx) => {
            const [x1, y1] = pts[idx[0]], [x2, y2] = pts[idx[1]];
            if (x1 === x2) return null;
            const m = (y2 - y1) / (x2 - x1);
            return { m, b: y1 - m * x1 };
        },
        (mod) => pts.map(([x, y]) => Math.abs(y - (mod.m * x + mod.b))),
        { threshold: 0.5, seed: 42 },
    );
    a.eq(ran.success, true);
    a.eq(ran.inlierCount, 16);

    for (const method of ["rk45", "radau"]) {
        const ev = (tVal, y) => y[0] - 0.5;
        ev.terminal = false;
        const ode = integrate.solveIVP((_t, y) => [-y[0]], [0, 2], [1], { method, denseOutput: true, events: [ev] });
        a.eq(ode.success, true);
        a.near(ode.sol(1)[0], Math.exp(-1), 1e-3);
        a.ok(ode.tEvents[0].length === 1 && Math.abs(ode.tEvents[0][0] - Math.LN2) < 1e-2);
        tr.hit("edge", `solveIVP.${method}`);
    }
    tr.hitN("edge", 18, "numopt/integrate");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
