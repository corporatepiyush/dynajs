// Reference for the Date extensions, written with standard Date methods only so local time is the same on both sides.
const D = (p) => new Date(p[0], p[1], p[2], p[3], p[4], p[5], p[6]);
export const make = D;
const moved = (d, y = 0, mo = 0, day = 0, h = 0, mi = 0, s = 0, ms = 0) => { const c = new Date(d.getTime()); if (y || mo || day) c.setFullYear(c.getFullYear() + y, c.getMonth() + mo, c.getDate() + day); c.setTime(c.getTime() + h * 36e5 + mi * 6e4 + s * 1e3 + ms); return c; };
const midnight = (d, y, mo, day) => new Date(d.getTime()).setFullYear(y, mo, day) && new Date(new Date(d.getTime()).setFullYear(y, mo, day)).setHours(0, 0, 0, 0);
const isoWeek = (d) => { const t = new Date(Date.UTC(d.getFullYear(), d.getMonth(), d.getDate())); t.setUTCDate(t.getUTCDate() + 4 - (t.getUTCDay() || 7)); return Math.ceil(((t - Date.UTC(t.getUTCFullYear(), 0, 1)) / 864e5 + 1) / 7); };

export const UNIT = { milliseconds: 1, seconds: 1e3, minutes: 6e4, hours: 36e5, days: 864e5, weeks: 6048e5 };
export const ADD = {
    addMilliseconds: (d, n) => moved(d, 0, 0, 0, 0, 0, 0, n), addSeconds: (d, n) => moved(d, 0, 0, 0, 0, 0, n), addMinutes: (d, n) => moved(d, 0, 0, 0, 0, n), addHours: (d, n) => moved(d, 0, 0, 0, n),
    addDays: (d, n) => moved(d, 0, 0, n), addWeeks: (d, n) => moved(d, 0, 0, 7 * n), addMonths: (d, n) => moved(d, 0, n), addYears: (d, n) => moved(d, n),
};
export const REF = {
    isValid: (d) => !Number.isNaN(d.getTime()), isWeekday: (d) => d.getDay() % 6 !== 0, isWeekend: (d) => d.getDay() % 6 === 0,
    isLeapYear: (d) => new Date(d.getFullYear(), 1, 29).getDate() === 29,
    getISOWeek: isoWeek, daysInMonth: (d) => new Date(d.getFullYear(), d.getMonth() + 1, 0).getDate(),
    beginningOfDay: (d) => new Date(new Date(d.getTime()).setHours(0, 0, 0, 0)), endOfDay: (d) => new Date(new Date(d.getTime()).setHours(23, 59, 59, 999)),
    beginningOfMonth: (d) => new Date(midnight(d, d.getFullYear(), d.getMonth(), 1)), endOfMonth: (d) => new Date(new Date(midnight(d, d.getFullYear(), d.getMonth() + 1, 0)).setHours(23, 59, 59, 999)),
    beginningOfYear: (d) => new Date(midnight(d, d.getFullYear(), 0, 1)), endOfYear: (d) => new Date(new Date(midnight(d, d.getFullYear(), 11, 31)).setHours(23, 59, 59, 999)),
    clone: (d) => new Date(d.getTime()), iso: (d) => d.toISOString(), toGMTString: (d) => d.toUTCString(), getYear: (d) => d.getFullYear() - 1900,
};
for (const [i, name] of ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"].entries()) REF["is" + name] = (d) => d.getDay() === i;
for (const [i, name] of ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"].entries()) REF["is" + name] = (d) => d.getMonth() === i;
