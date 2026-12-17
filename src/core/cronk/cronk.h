#ifndef DYN_CRONK_CRONK_H
#define DYN_CRONK_CRONK_H

#include <stddef.h>
#include <stdint.h>
#include "../dyn-harden.h"

#define CRONK_EXT 1u
#define CRONK_DAY_AND 2u
#define CRONK_F5 4u
#define CRONK_F6 8u
#define CRONK_MAX_EXPR 512
#define CRONK_NONE INT64_MIN
#define CRONK_TIME_MAX 8640000000000LL
#define CRONK_YEARS_AHEAD 400

typedef struct {
    uint64_t sec, min, hour, dom, domL, domW, mon;
    uint8_t dow, dowLast;
    uint8_t dowNth[7];
    uint8_t domLW, domStar, dowStar, dayAnd, hasSec, reboot;
} cronk_t;

typedef struct cronk_tz cronk_tz_t;

DYN_MUST_USE int cronk_parse(const char* s, size_t n, unsigned flags, cronk_t* out, char* err, size_t errcap);

DYN_MUST_USE cronk_tz_t* cronk_tz_cached(const char* name, size_t n);
DYN_MUST_USE cronk_tz_t* cronk_tz_load_in(const char* tzdir, const char* name, size_t n, char* err, size_t errcap);
DYN_MUST_USE cronk_tz_t* cronk_tz_load(const char* name, size_t n, char* err, size_t errcap);
DYN_MUST_USE cronk_tz_t* cronk_tz_from_posix(const char* tzstr, size_t n);
cronk_tz_t* cronk_tz_ref(cronk_tz_t* tz);
void cronk_tz_unref(cronk_tz_t* tz);
DYN_MUST_USE int cronk_tz_parse_file(const uint8_t* buf, size_t n, cronk_tz_t** out);
int32_t cronk_tz_offset(const cronk_tz_t* tz, int64_t utc, int* isdst);
DYN_MUST_USE int cronk_tz_next_transition(const cronk_tz_t* tz, int64_t after, int64_t* t, int32_t* off_after);
DYN_MUST_USE int cronk_tz_local(const cronk_tz_t* tz, int64_t local, int64_t* utc, int64_t* gap_end);
const char* cronk_tz_name(const cronk_tz_t* tz);

int64_t cronk_days_from_civil(int64_t y, int m, int d);
void cronk_civil_from_days(int64_t z, int64_t* y, int* m, int* d);

int64_t cronk_match_next(const cronk_t* c, int64_t local_ge);
int64_t cronk_match_prev(const cronk_t* c, int64_t local_le);
int64_t cronk_next(const cronk_t* c, const cronk_tz_t* tz, int64_t after_utc);
int64_t cronk_prev(const cronk_t* c, const cronk_tz_t* tz, int64_t before_utc);
int cronk_matches(const cronk_t* c, const cronk_tz_t* tz, int64_t utc);

#endif
