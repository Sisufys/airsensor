#pragma once

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Sun elevation above the horizon (degrees) at unix time t for a location (low-precision, ~0.1 deg). */
float sun_elevation_deg(time_t t, float lat_deg, float lon_deg);

/** Elevation at sunrise / sunset (upper limb on the horizon, with refraction). */
#define SUN_HORIZON_DEG (-0.833f)

#ifdef __cplusplus
}
#endif
