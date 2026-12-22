/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:ts
/**
 * dyna:ts -- Time-series analysis & state-space forecasting:
 * single-pass compensated/SIMD rolling windows, coordinate-compressed Fenwick rolling quantiles,
 * exponential weighted moving windows, ACF/PACF, Cleveland (1990) STL decomposition,
 * Augmented Dickey-Fuller unit-root test, Joseph-form / EKF KalmanFilter + RTS smoother, and Sakoe-Chiba DTW.
 *
 * Time-axis contract with dyna:dataframe:
 * Pass a numeric column (`df.TO_COLUMNS().price` or `Float64Array`), a 2D column-major/row-major batch `[time][series]`
 * for SIMD multi-series rolling aggregations, or `{ values, index }` (validates numeric series payload).
 */
declare module "dyna:ts" {
    /** 1-D series input accepted across dyna:ts functions (plain array, TypedArray, or `{ values, index? }`). */
    type SeriesInput = ArrayLike<number> | Float64Array | { values: ArrayLike<number> | Float64Array; index?: ArrayLike<number | bigint | Date> };

    /** Multi-column / batch series input `[time][col]` accepted by rollingMean/rollingStd/rollingVar. */
    type SeriesBatchInput = SeriesInput | readonly (ArrayLike<number> | Float64Array)[];

    /** Options for trailing rolling mean/std/variance. */
    interface RollingOptions {
        /** Minimum finite observations in window before emitting a non-NaN value. Default: `window`. */
        minPeriods?: number;
        /** Delta degrees of freedom (`0` population, `1` sample). Default: `1`. */
        ddof?: 0 | 1;
    }

    /** Rolling quantile options. */
    interface RollingQuantileOptions {
        minPeriods?: number;
    }

    /** Decay specification for `ewm` (supply exactly one of `span`, `alpha`, `halflife`, or `com`). */
    interface EwmOptions {
        span?: number;
        alpha?: number;
        halflife?: number;
        com?: number;
        adjust?: boolean;
        ignoreNA?: boolean;
        minPeriods?: number;
    }

    /** Exponentially weighted moving window object (pandas `ewm` parity). */
    interface EwmWindow {
        mean(): Float64Array;
        std(opts?: number | { ddof?: 0 | 1 }): Float64Array;
        var(opts?: number | { ddof?: 0 | 1 }): Float64Array;
    }

    /** Result returned by `acf` when `alpha` is specified. */
    interface AcfConfResult {
        values: Float64Array;
        lower: Float64Array;
        upper: Float64Array;
    }

    /** STL decomposition options (Cleveland et al. 1990). */
    interface StlOptions {
        seasonal?: number;
        trend?: number;
        lowPass?: number;
        seasonalDeg?: 0 | 1;
        trendDeg?: 0 | 1;
        lowPassDeg?: 0 | 1;
        seasonalJump?: number;
        trendJump?: number;
        lowPassJump?: number;
        robust?: boolean;
        innerIter?: number;
        outerIter?: number;
    }

    /** Result of STL seasonal-trend decomposition. */
    interface StlResult {
        trend: Float64Array;
        seasonal: Float64Array;
        resid: Float64Array;
        weights: Float64Array;
    }

    /** Result of Augmented Dickey-Fuller unit-root test (`statsmodels.tsa.stattools.adfuller` parity). */
    interface AdfullerResult {
        statistic: number;
        pvalue: number;
        usedlag: number;
        nobs: number;
        criticalValues: { "1%": number; "5%": number; "10%": number };
        icbest: number;
    }

    /** Options for Dynamic Time Warping (`dtw`). */
    interface DtwOptions {
        /** Sakoe-Chiba warping band radius (O(N * band) memory). */
        band?: number;
        dist?: "euclidean" | "sqeuclidean" | "abs" | "cosine";
        returnPath?: boolean;
    }

    /** Result of Dynamic Time Warping. */
    interface DtwResult {
        distance: number;
        path?: Array<[number, number]>;
    }

    /** Batch filter / RTS smoother output from `KalmanFilter`. */
    interface KalmanBatchResult {
        x: Float64Array[];
        P: Float64Array[][];
        logLikelihood: number;
    }

    /** Computes O(n) compensated trailing rolling mean (single series or SIMD across columns). */
    function rollingMean(series: SeriesInput, window: number, opts?: RollingOptions): Float64Array;
    function rollingMean(series: readonly (ArrayLike<number> | Float64Array)[], window: number, opts?: RollingOptions): Float64Array[];

    /** Computes O(n) Welford trailing rolling standard deviation (`sqrt` of `rollingVar`). */
    function rollingStd(series: SeriesInput, window: number, opts?: RollingOptions): Float64Array;
    function rollingStd(series: readonly (ArrayLike<number> | Float64Array)[], window: number, opts?: RollingOptions): Float64Array[];

    /** Computes O(n) Welford trailing rolling variance. */
    function rollingVar(series: SeriesInput, window: number, opts?: RollingOptions): Float64Array;
    function rollingVar(series: readonly (ArrayLike<number> | Float64Array)[], window: number, opts?: RollingOptions): Float64Array[];

    /** Computes O(n log n) trailing rolling quantile via coordinate-compressed Fenwick tree with linear interpolation on the worker pool. */
    function rollingQuantile(series: SeriesInput, window: number, q: number, opts?: RollingQuantileOptions): Promise<Float64Array>;

    /** Constructs an exponentially weighted moving window object supporting `adjust` = true/false and `ignoreNA`. */
    function ewm(series: SeriesInput, opts: EwmOptions): EwmWindow;

    /** Computes sample autocorrelation up to `nlags` on the worker pool, optionally with Bartlett confidence bounds. */
    function acf(series: SeriesInput, opts?: { nlags?: number; adjusted?: boolean }): Promise<Float64Array>;
    function acf(series: SeriesInput, opts: { nlags?: number; adjusted?: boolean; alpha: number }): Promise<AcfConfResult>;

    /** Computes partial autocorrelation up to `nlags` via Yule-Walker / Levinson-Durbin recursion on the worker pool. */
    function pacf(series: SeriesInput, opts?: { nlags?: number }): Promise<Float64Array>;

    /** Decomposes a series into trend, seasonal, and residual components via Loess (Cleveland et al. 1990) on the worker pool. */
    function stlDecompose(series: SeriesInput, period: number, opts?: StlOptions): Promise<StlResult>;

    /** Augmented Dickey-Fuller unit-root test using MacKinnon (1994/2010) response-surface p-values and critical values on the worker pool. */
    function adfuller(
        series: SeriesInput,
        opts?: { maxlag?: number | null; regression?: "c" | "ct" | "ctt" | "n"; autolag?: "AIC" | "BIC" | "t-stat" | null },
    ): Promise<AdfullerResult>;

    /** Dynamic Time Warping with optional Sakoe-Chiba band and warping path recovery on the worker pool. */
    function dtw(a: SeriesBatchInput, b: SeriesBatchInput, opts?: DtwOptions): Promise<DtwResult>;

    /** Linear and Extended Kalman Filter with Joseph-form covariance updates, missing observations, and RTS smoothing. */
    class KalmanFilter {
        constructor(opts: {
            dimX: number;
            dimZ: number;
            F?: ArrayLike<number>[];
            H?: ArrayLike<number>[];
            Q?: ArrayLike<number>[];
            R?: ArrayLike<number>[];
            x0?: ArrayLike<number>;
            P0?: ArrayLike<number>[];
        });
        predict(opts?: {
            F?: ArrayLike<number>[];
            Q?: ArrayLike<number>[];
            fx?: (x: Float64Array) => ArrayLike<number>;
            FJac?: (x: Float64Array) => ArrayLike<number>[];
            B?: ArrayLike<number>[];
            u?: ArrayLike<number>;
        }): this;
        update(
            z: ArrayLike<number> | null | undefined,
            opts?: {
                H?: ArrayLike<number>[];
                R?: ArrayLike<number>[];
                hx?: (x: Float64Array) => ArrayLike<number>;
                HJac?: (x: Float64Array) => ArrayLike<number>[];
            },
        ): this;
        filter(observations: readonly (ArrayLike<number> | null | undefined)[]): KalmanBatchResult;
        smooth(observations: readonly (ArrayLike<number> | null | undefined)[]): KalmanBatchResult;
        readonly x: Float64Array;
        readonly P: Float64Array[];
        readonly logLikelihood: number;
    }
}
