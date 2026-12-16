// What newlib lacks for RemGlk (MIT, third_party/remglk), included by every RemGlk wrapper before the
// vendored source: timespec_get() (C11) and timegm().
#pragma once

#include <sys/time.h>
#include <time.h>

#ifndef TIME_UTC
#define TIME_UTC 1
static inline int inx_timespec_get(struct timespec* ts, int base) {
  if (base != TIME_UTC) return 0;
  struct timeval tv;
  gettimeofday(&tv, NULL);
  ts->tv_sec = tv.tv_sec;
  ts->tv_nsec = tv.tv_usec * 1000L;
  return base;
}
#define timespec_get inx_timespec_get
#endif

/** UTC broken-down time to seconds since the epoch (days-from-civil, no time zone). */
static inline time_t inx_timegm(struct tm* tm) {
  long long year = tm->tm_year + 1900LL;
  const long long month = tm->tm_mon + 1;
  year -= month <= 2;
  const long long era = (year >= 0 ? year : year - 399) / 400;
  const long long yearOfEra = year - era * 400;
  const long long dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + tm->tm_mday - 1;
  const long long dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  const long long days = era * 146097 + dayOfEra - 719468;
  return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}
#define timegm inx_timegm
