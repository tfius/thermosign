/**
 * @file astro.c
 * @brief Moon phase (mean synodic month from a known new moon) and sunrise/sunset
 *        (NOAA "sunrise equation" approximation, about a minute accurate).
 */
#include <math.h>

#include "astro.h"

#define DEG (3.14159265f / 180.0f)
#define SYNODIC_DAYS 29.530588853f
#define REF_NEW_MOON 947182440u  // 2000-01-06 18:14 UTC

void astro_moon(uint32_t epoch, ASTRO_MOON_T *m)
{
    static const char *const names[] = {"New moon",  "Waxing crescent", "First quarter", "Waxing gibbous",
                                        "Full moon", "Waning gibbous",  "Last quarter",  "Waning crescent"};
    float days = (float)((double)(epoch - REF_NEW_MOON) / 86400.0);
    float p = fmodf(days / SYNODIC_DAYS, 1.0f);

    if (p < 0) {
        p += 1.0f;
    }
    m->phase = (int16_t)(p * 1000.0f);
    m->illum = (int16_t)((1.0f - cosf(2.0f * 3.14159265f * p)) * 50.0f + 0.5f);
    m->name = names[(int)(p * 8.0f + 0.5f) % 8];
    m->days_to_full = (int16_t)(((p <= 0.5f) ? (0.5f - p) : (1.5f - p)) * SYNODIC_DAYS + 0.5f);
}

static float __norm360(float a)
{
    a = fmodf(a, 360.0f);
    return a < 0 ? a + 360.0f : a;
}

/* UT hours of sunrise (@rising) or sunset on day-of-year @n; < 0 if it doesn't happen. */
static float __sun_ut(int n, bool rising, float lat, float lon)
{
    float lng_h = lon / 15.0f;
    float t = n + ((rising ? 6.0f : 18.0f) - lng_h) / 24.0f;
    float M = 0.9856f * t - 3.289f;
    float L = __norm360(M + 1.916f * sinf(M * DEG) + 0.020f * sinf(2 * M * DEG) + 282.634f);
    float RA = __norm360(atanf(0.91764f * tanf(L * DEG)) / DEG);
    float sin_dec, cos_dec, cos_h, H, T;

    RA = (RA + (floorf(L / 90.0f) * 90.0f - floorf(RA / 90.0f) * 90.0f)) / 15.0f;
    sin_dec = 0.39782f * sinf(L * DEG);
    cos_dec = cosf(asinf(sin_dec));
    cos_h = (cosf(90.833f * DEG) - sin_dec * sinf(lat * DEG)) / (cos_dec * cosf(lat * DEG));
    if (cos_h > 1.0f || cos_h < -1.0f) {
        return -1.0f;
    }
    H = (rising ? 360.0f - acosf(cos_h) / DEG : acosf(cos_h) / DEG) / 15.0f;
    T = H + RA - 0.06571f * t - 6.622f;
    return fmodf(T - lng_h + 48.0f, 24.0f);
}

bool astro_sun(uint32_t epoch, int32_t zone_s, float lat, float lon, int16_t *rise_min, int16_t *set_min)
{
    /* day of the year of the local date */
    int64_t local = (int64_t)epoch + zone_s;
    int64_t days = local / 86400;  // days since 1970-01-01 (local)
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy_mar = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy_mar + 2) / 153, month = mp < 10 ? mp + 3 : mp - 9;
    int64_t jan1, n;
    float r, s;

    y += (month <= 2);
    {   /* days from civil (y, 1, 1) */
        int64_t yy = y - 1, e = (yy >= 0 ? yy : yy - 399) / 400, ye = yy - e * 400;
        int64_t de = ye * 365 + ye / 4 - ye / 100 + (153 * (1 + 9) + 2) / 5;  // Jan 1 = month index 10
        jan1 = e * 146097 + de - 719468;
    }
    n = days - jan1 + 1;

    r = __sun_ut((int)n, true, lat, lon);
    s = __sun_ut((int)n, false, lat, lon);
    if (r < 0 || s < 0) {
        return false;
    }
    *rise_min = (int16_t)((int32_t)(r * 60.0f + zone_s / 60 + 1440) % 1440);
    *set_min = (int16_t)((int32_t)(s * 60.0f + zone_s / 60 + 1440) % 1440);
    return true;
}
