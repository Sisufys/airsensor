#include "sun.h"

#include <math.h>

#define DEG (M_PI / 180.0)

// Approximate solar position (U.S. Naval Observatory low-precision formulas, good to ~0.01 deg
// in declination for 1950..2050), then elevation from the local hour angle.
float sun_elevation_deg(time_t t, float lat_deg, float lon_deg)
{
    double d = ((double)t - 946728000.0) / 86400.0; // days since J2000.0 (2000-01-01 12:00 UTC)
    double g = fmod(357.529 + 0.98560028 * d, 360.0) * DEG;      // mean anomaly
    double q = fmod(280.459 + 0.98564736 * d, 360.0);            // mean longitude (deg)
    double l = (q + 1.915 * sin(g) + 0.020 * sin(2 * g)) * DEG; // ecliptic longitude
    double e = (23.439 - 0.00000036 * d) * DEG;                  // obliquity
    double ra = atan2(cos(e) * sin(l), cos(l));
    double dec = asin(sin(e) * sin(l));
    double gmst_h = fmod(18.697374558 + 24.06570982441908 * d, 24.0);
    double ha = (gmst_h * 15.0 + lon_deg) * DEG - ra; // local hour angle
    double lat = lat_deg * DEG;
    double sin_el = sin(lat) * sin(dec) + cos(lat) * cos(dec) * cos(ha);
    return (float)(asin(sin_el) / DEG);
}
