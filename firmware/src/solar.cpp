#include "solar.h"

#include <math.h>

namespace solar {
namespace {

constexpr double kDeg = M_PI / 180.0;

double wrapMinutes(double m) {
  m = fmod(m, 1440.0);
  return m < 0 ? m + 1440.0 : m;
}

}  // namespace

int32_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int32_t>(doe) - 719468;
}

Day compute(int year, int month, int day, double lat, double lon, int utcOffsetMin) {
  // Julian day at local noon of the date (NOAA spreadsheet: the sun's position at that time).
  const double jd = daysFromCivil(year, month, day) + 2440587.5 + 0.5 - utcOffsetMin / 1440.0;
  const double t = (jd - 2451545.0) / 36525.0;

  const double l0 = fmod(280.46646 + t * (36000.76983 + t * 0.0003032), 360.0);
  const double m = 357.52911 + t * (35999.05029 - 0.0001537 * t);
  const double e = 0.016708634 - t * (0.000042037 + 0.0000001267 * t);
  const double c = sin(m * kDeg) * (1.914602 - t * (0.004817 + 0.000014 * t)) +
                   sin(2 * m * kDeg) * (0.019993 - 0.000101 * t) + sin(3 * m * kDeg) * 0.000289;
  const double omega = 125.04 - 1934.136 * t;
  const double appLong = l0 + c - 0.00569 - 0.00478 * sin(omega * kDeg);
  const double eps0 = 23.0 + (26.0 + (21.448 - t * (46.815 + t * (0.00059 - t * 0.001813))) / 60.0) / 60.0;
  const double eps = eps0 + 0.00256 * cos(omega * kDeg);
  const double decl = asin(sin(eps * kDeg) * sin(appLong * kDeg));

  const double y = tan(eps * kDeg / 2) * tan(eps * kDeg / 2);
  const double eqTime = 4.0 / kDeg *
                        (y * sin(2 * l0 * kDeg) - 2 * e * sin(m * kDeg) +
                         4 * e * y * sin(m * kDeg) * cos(2 * l0 * kDeg) - 0.5 * y * y * sin(4 * l0 * kDeg) -
                         1.25 * e * e * sin(2 * m * kDeg));

  Day out;
  const double noon = 720.0 - 4.0 * lon - eqTime + utcOffsetMin;
  out.noon = static_cast<int>(lround(wrapMinutes(noon))) % 1440;

  const double cosHa = cos(90.833 * kDeg) / (cos(lat * kDeg) * cos(decl)) - tan(lat * kDeg) * tan(decl);
  if (cosHa > 1.0) {
    out.polar = Polar::Night;
    return out;
  }
  if (cosHa < -1.0) {
    out.polar = Polar::Day;
    return out;
  }
  const double ha = acos(cosHa) / kDeg;
  out.sunrise = static_cast<int>(lround(wrapMinutes(noon - 4.0 * ha))) % 1440;
  out.sunset = static_cast<int>(lround(wrapMinutes(noon + 4.0 * ha))) % 1440;
  return out;
}

}  // namespace solar
