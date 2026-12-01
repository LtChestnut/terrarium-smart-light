// Sunrise and sunset: the NOAA solar calculator algorithm (Meeus), on the device.
//
// Uses the standard -0.833 deg altitude (refraction plus the sun's radius). Accurate to about
// a minute between the polar circles; above them it reports polar day or night instead.
#pragma once

#include <stdint.h>

namespace solar {

enum class Polar : int8_t { None = 0, Day = 1, Night = -1 };

struct Day {
  Polar polar = Polar::None;
  int sunrise = -1;  // local minute of day, -1 during polar day/night
  int sunset = -1;
  int noon = 720;    // local solar noon, always set
};

// For the local calendar date y-m-d at latitude/longitude (degrees, north/east positive).
// utcOffsetMin = local time - UTC on that date (minutes, east positive, including DST).
Day compute(int year, int month, int day, double lat, double lon, int utcOffsetMin);

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's algorithm).
int32_t daysFromCivil(int y, int m, int d);

}  // namespace solar
