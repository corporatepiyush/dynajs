/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:cron
/** dyna:cron — cron expressions with IANA time zones (CronSchedule) and an in-process timer Scheduler. Times are epoch milliseconds, fires fall on whole seconds, |ms| <= 8.64e15.
 *  Zones come from the system tz database (TZDIR, /usr/share/zoneinfo, /var/db/timezone/zoneinfo; loaded once per name, at most 32 cached); "UTC" and fixed offsets need no files. A file with more than 12 transitions within 55 hours is refused as malformed. */
declare module "dyna:cron" {
    /** Options of CronSchedule, validate and Scheduler.add; wrong types throw TypeError. */
    interface CronOptions {
        /** IANA name, "UTC" (default), "local" (TZ name, path or POSIX string, else /etc/localtime), or a fixed "+hh", "+hhmm", "+hh:mm"
         *  offset; unknown names throw RangeError. Leap-second (right/) zone files are converted to POSIX time. */
        timeZone?: string;
        /** Default false. Enables Quartz L, L-n, LW, nW (day of month), nL and n#k (day of week, 0/7 = Sunday), "?" and a/n steps; without it these are SyntaxError. */
        extensions?: boolean;
        /** Require exactly 5 (minute first) or 6 (second first) fields; default accepts both. Aliases such as @daily ignore it. */
        fields?: 5 | 6;
        /** "or" (default, Vixie: day-of-month OR day-of-week when neither field starts with "*" or "?", else AND) or "and" (always both). */
        dayMatch?: "or" | "and";
    }
    /** A parsed cron expression (POSIX/Vixie: lists, ranges, steps, JAN-DEC and SUN-SAT names, @yearly @annually @monthly @weekly @daily @midnight @hourly @reboot).
     *  DST: a local time that exists twice fires once, at its first occurrence; local times inside a skipped interval fire once, at the first instant after it. Search is bounded to 400 years ahead/back. */
    class CronSchedule {
        /** Throws SyntaxError for an invalid expression (at most 512 bytes, printable ASCII), RangeError for an unknown zone, TypeError for wrong types. */
        constructor(expression: string, options?: CronOptions);
        readonly expression: string;
        readonly timeZone: string;
        readonly hasSeconds: boolean;
        /** True for @reboot: it has no calendar fires; Scheduler runs it once at start(). */
        readonly reboot: boolean;
        /** First fire strictly after `fromMs` (default now), or null when none exists (impossible dates, @reboot, out of range). RangeError when |fromMs| > 8.64e15 or not finite. */
        next(fromMs?: number): number | null;
        /** Last fire strictly before `fromMs` (default now), or null. */
        prev(fromMs?: number): number | null;
        /** True when `ms` is exactly a fire time. */
        matches(ms: number): boolean;
        /** Fires in (startMs, endMs], ascending; RangeError when more than `limit` (default 10000, max 1e6) fall in the range. Interruptible. */
        between(startMs: number, endMs: number, limit?: number): number[];
    }
    /** Null when `expression` (and options.timeZone) are valid, else the error message; throws only for wrong argument types. */
    function validate(expression: string, options?: CronOptions): string | null;
    /** UTC offset in seconds of a zone at `ms` (default now); RangeError for an unknown zone. */
    function zoneOffset(timeZone: string, ms?: number): number;

    /** Handed to a job function. */
    interface JobContext {
        readonly name: string;
        /** The nominal fire time (ms), never shifted by jitter or lateness. */
        readonly scheduledAt: number;
        readonly startedAt: number;
        /** Aborted by stop({ abort: true }) or the scheduler's own signal. */
        readonly signal: AbortSignal;
    }
    /** Misfire, overlap and jitter options, per scheduler and overridable per job; invalid values throw TypeError/RangeError from the constructor or add(). */
    interface JobPolicyOptions {
        /** What a fire does while the job still runs: "skip" (default, counted in skipped), "queue" (run later, at most maxQueue), "parallel" (at most maxParallel at once). */
        overlap?: "skip" | "queue" | "parallel";
        /** Fires missed while the loop was blocked or the host slept: "skip" (default: run only the latest, and only within misfireGraceMs), "one" (run the latest once),
         *  "all" (up to maxCatchUp, oldest dropped first, each still subject to overlap: use "queue" or "parallel" to run them all). */
        catchUp?: "skip" | "one" | "all";
        /** 0..86400000, default 60000. */
        misfireGraceMs?: number;
        /** 1..10000, default 100. */
        maxCatchUp?: number;
        /** 0..10000, default 100. */
        maxQueue?: number;
        /** 1..1000, default 16. */
        maxParallel?: number;
        /** Each run starts a uniform 0..jitterMs later (0..86400000, default 0); the next fire is computed from the nominal time, so jitter never accumulates. */
        jitterMs?: number;
    }
    /** Options of new Scheduler(). */
    interface SchedulerOptions extends JobPolicyOptions {
        /** Called with a job's error and { name, scheduledAt } (name "" and 0 for a clock failure, retried in 60 s; a throwing schedule: its name and 0, unscheduled); what it throws or rejects is swallowed. */
        onError?: (error: unknown, info: { name: string; scheduledAt: number }) => void;
        /** Clock override in ms, default Date.now; a throw or a non-finite value propagates from add(), start() and runNow(). */
        now?: () => number;
        /** Aborting is stop({ abort: true }); a signal already aborted makes start() throw TypeError. */
        signal?: AbortSignal;
    }
    interface JobInfo {
        readonly name: string;
        /** Next fire in ms or null. */
        readonly next: number | null;
        readonly running: number;
        readonly queued: number;
        readonly runs: number;
        readonly errors: number;
        readonly skipped: number;
        readonly missed: number;
        readonly lastRun: number | null;
        readonly lastError: unknown;
    }
    /** One loop timer armed for the earliest fire (heap), re-armed at most every 60 s so wall-clock steps are noticed; fires derive from the schedule, not from when the last run ended (no drift). Job errors never throw: they reach onError and jobs(). */
    class Scheduler {
        constructor(options?: SchedulerOptions);
        readonly size: number;
        /** Runs in flight, including queued-for-jitter ones. */
        readonly running: number;
        readonly started: boolean;
        /** Throws TypeError for a duplicate or invalid name (1..256 chars), non-function, or CronOptions beside a CronSchedule object; SyntaxError for a bad schedule.
         *  Adding to a started scheduler schedules at once, except @reboot, which waits for the next start(). */
        add(name: string, schedule: string | CronSchedule, fn: (ctx: JobContext) => unknown, options?: CronOptions & JobPolicyOptions): this;
        /** In-flight runs finish, queued and jitter-pending runs are dropped; returns whether the job existed. */
        remove(name: string): boolean;
        jobs(): JobInfo[];
        /** Idempotent; @reboot jobs run once now. */
        start(): this;
        /** Stops timers and drops queued and jitter-pending runs; resolves when in-flight runs settle, so a job must not await it. Rejects only a bad argument. */
        stop(options?: { abort?: boolean }): Promise<void>;
        /** Runs a job now outside its schedule and overlap policy; rejects with the job's error or for an unknown name. */
        runNow(name: string): Promise<unknown>;
    }
}
