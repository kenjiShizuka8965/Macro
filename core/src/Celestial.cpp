#include "macro/core/Celestial.hpp"

#include <algorithm>
#include <cmath>

namespace macro {

namespace {

constexpr double kDeg = 3.14159265358979323846 / 180.0;
double Wrap360(double a) { a = std::fmod(a, 360.0); return a < 0 ? a + 360.0 : a; }

struct Equatorial { double ra, dec, distanceKm; }; // radians, radians

/// The sun (Meeus ch. 25, low accuracy): apparent right ascension / declination.
Equatorial Sun(double T) {
    const double L0 = Wrap360(280.46646 + 36000.76983 * T + 0.0003032 * T * T);
    const double M = Wrap360(357.52911 + 35999.05029 * T - 0.0001537 * T * T) * kDeg;
    const double C = (1.914602 - 0.004817 * T - 0.000014 * T * T) * std::sin(M) + (0.019993 - 0.000101 * T) * std::sin(2 * M) + 0.000289 * std::sin(3 * M);
    const double omega = (125.04 - 1934.136 * T) * kDeg;
    const double lambda = (L0 + C - 0.00569 - 0.00478 * std::sin(omega)) * kDeg;
    const double eps = (23.439291 - 0.0130042 * T + 0.00256 * std::cos(omega)) * kDeg;
    const double e = 0.016708634 - 0.000042037 * T;
    const double R = 1.000001018 * (1 - e * e) / (1 + e * std::cos(M + C * kDeg)); // AU
    return {std::atan2(std::cos(eps) * std::sin(lambda), std::cos(lambda)), std::asin(std::sin(eps) * std::sin(lambda)), R * 149597870.7};
}

/// The moon (Meeus ch. 47, the larger periodic terms): right ascension / declination / distance.
Equatorial Moon(double T) {
    const double Lp = Wrap360(218.3164477 + 481267.88123421 * T);
    const double D = Wrap360(297.8501921 + 445267.1114034 * T) * kDeg;
    const double M = Wrap360(357.5291092 + 35999.0502909 * T) * kDeg;
    const double Mp = Wrap360(134.9633964 + 477198.8675055 * T) * kDeg;
    const double F = Wrap360(93.2720950 + 483202.0175233 * T) * kDeg;
    const double E = 1 - 0.002516 * T;
    struct Term { int d, m, mp, f; double l, r; };
    static constexpr Term kLR[] = {
        {0, 0, 1, 0, 6288774, -20905355}, {2, 0, -1, 0, 1274027, -3699111}, {2, 0, 0, 0, 658314, -2955968}, {0, 0, 2, 0, 213618, -569925},
        {0, 1, 0, 0, -185116, 48888},     {0, 0, 0, 2, -114332, -3149},     {2, 0, -2, 0, 58793, 246158},   {2, -1, -1, 0, 57066, -152138},
        {2, 0, 1, 0, 53322, -170733},     {2, -1, 0, 0, 45758, -204586},    {0, 1, -1, 0, -40923, -129620}, {1, 0, 0, 0, -34720, 108743},
        {0, 1, 1, 0, -30383, 104755},     {2, 0, 0, -2, 15327, 10321},      {0, 0, 1, 2, -12528, 0},        {0, 0, 1, -2, 10980, 79661},
        {4, 0, -1, 0, 10675, -34782},     {0, 0, 3, 0, 10034, -23210},      {4, 0, -2, 0, 8548, -21636},    {2, 1, -1, 0, -7888, 24208},
        {2, 1, 0, 0, -6766, 30824},       {1, 0, -1, 0, -5163, -8379},      {1, 1, 0, 0, 4987, -16675},     {2, -1, 1, 0, 4036, -12831},
    };
    static constexpr struct { int d, m, mp, f; double b; } kB[] = {
        {0, 0, 0, 1, 5128122}, {0, 0, 1, 1, 280602}, {0, 0, 1, -1, 277693}, {2, 0, 0, -1, 173237}, {2, 0, -1, 1, 55413}, {2, 0, -1, -1, 46271},
        {2, 0, 0, 1, 32573},   {0, 0, 2, 1, 17198},  {2, 0, 1, -1, 9266},   {0, 0, 2, -1, 8822},   {2, -1, 0, -1, 8216}, {2, 0, -2, -1, 4324},
    };
    double sl = 0, sr = 0, sb = 0;
    for (const Term& t : kLR) {
        const double arg = t.d * D + t.m * M + t.mp * Mp + t.f * F, e = t.m == 0 ? 1.0 : (std::abs(t.m) == 1 ? E : E * E);
        sl += t.l * e * std::sin(arg), sr += t.r * e * std::cos(arg);
    }
    for (const auto& t : kB) {
        const double arg = t.d * D + t.m * M + t.mp * Mp + t.f * F, e = t.m == 0 ? 1.0 : (std::abs(t.m) == 1 ? E : E * E);
        sb += t.b * e * std::sin(arg);
    }
    const double lambda = (Lp + sl / 1e6) * kDeg, beta = (sb / 1e6) * kDeg, dist = 385000.56 + sr / 1000.0;
    const double eps = 23.439291 * kDeg;
    const double ra = std::atan2(std::sin(lambda) * std::cos(eps) - std::tan(beta) * std::sin(eps), std::cos(lambda));
    const double dec = std::asin(std::sin(beta) * std::cos(eps) + std::cos(beta) * std::sin(eps) * std::sin(lambda));
    return {ra, dec, dist};
}

/// Overlap area of two disks (radii a, b, centres d apart) over the area of disk a.
double DiskCovered(double a, double b, double d) {
    if (d >= a + b) { return 0.0; }
    if (d <= std::abs(b - a)) { return b >= a ? 1.0 : (b * b) / (a * a); }
    const double a2 = a * a, b2 = b * b;
    const double x = std::acos(std::clamp((d * d + a2 - b2) / (2 * d * a), -1.0, 1.0)), y = std::acos(std::clamp((d * d + b2 - a2) / (2 * d * b), -1.0, 1.0));
    const double area = a2 * x + b2 * y - 0.5 * std::sqrt(std::max(0.0, (-d + a + b) * (d + a - b) * (d - a + b) * (d + a + b)));
    return area / (3.14159265358979323846 * a2);
}

} // namespace

double JulianDay(int year, int month, int day, double hoursUtc) {
    if (month <= 2) { --year, month += 12; }
    const int A = year / 100, B = 2 - A + A / 4;
    return std::floor(365.25 * (year + 4716)) + std::floor(30.6001 * (month + 1)) + day + B - 1524.5 + hoursUtc / 24.0;
}

CelestialState Celestial(const CelestialTime& t) {
    const double jd = JulianDay(t.year, t.month, t.day, t.hoursUtc), T = (jd - 2451545.0) / 36525.0;
    // local sidereal time -> the hour angle; equatorial -> horizontal through the latitude
    const double gmst = Wrap360(280.46061837 + 360.98564736629 * (jd - 2451545.0) + 0.000387933 * T * T);
    const double lst = (gmst + t.longitude) * kDeg, lat = t.latitude * kDeg;
    const double north = double(t.northDegrees) * kDeg;
    // horizontal unit vector (east, up, north) -> world (x, y, -z) turned by northDegrees about y
    auto toWorld = [&](double e, double u, double n) {
        const double x = e * std::cos(north) + n * std::sin(north), z = e * std::sin(north) - n * std::cos(north);
        return Vec3{float(x), float(u), float(z)};
    };
    auto horizontal = [&](const Equatorial& q, float& altitude) {
        const double H = lst - q.ra;
        const double up = std::sin(lat) * std::sin(q.dec) + std::cos(lat) * std::cos(q.dec) * std::cos(H);
        const double east = -std::cos(q.dec) * std::sin(H);
        const double northC = std::cos(lat) * std::sin(q.dec) - std::sin(lat) * std::cos(q.dec) * std::cos(H);
        altitude = float(std::asin(std::clamp(up, -1.0, 1.0)) / kDeg);
        return toWorld(east, up, northC).Normalized();
    };
    CelestialState s;
    const Equatorial sun = Sun(T);
    Equatorial moon = Moon(T);
    // topocentric parallax of the moon (~1 deg): matters for eclipses - shift by the observer's position
    {
        const double H = lst - moon.ra, rho = 6378.14 / moon.distanceKm;
        const double ra2 = moon.ra - std::atan2(rho * std::cos(lat) * std::sin(H), std::cos(moon.dec) - rho * std::cos(lat) * std::cos(H));
        const double dec2 = std::atan2((std::sin(moon.dec) - rho * std::sin(lat)) * std::cos(moon.ra - ra2), std::cos(moon.dec) - rho * std::cos(lat) * std::cos(H));
        moon.ra = ra2, moon.dec = dec2;
    }
    s.sunDirection = horizontal(sun, s.sunAltitude);
    s.moonDirection = horizontal(moon, s.moonAltitude);
    s.sunAngularRadius = float(std::atan(696000.0 / sun.distanceKm));
    s.moonAngularRadius = float(std::atan(1737.4 / moon.distanceKm));
    const double cosElong = std::clamp(double(Dot(s.sunDirection, s.moonDirection)), -1.0, 1.0), elongation = std::acos(cosElong);
    s.moonIllumination = float((1.0 - cosElong) * 0.5); // ((1 + cos phase angle) / 2, phase angle ~ pi - elongation)
    s.sunVisible = float(1.0 - DiskCovered(s.sunAngularRadius, s.moonAngularRadius, elongation));
    // Earth's umbra at the moon's distance: ~0.75 deg radius (penumbra ~1.3): depth of the moon's centre in it
    const double fromAnti = 3.14159265358979323846 - elongation, umbra = 0.0128, penumbra = 0.0225;
    s.moonInUmbra = float(std::clamp((penumbra - fromAnti) / (penumbra - umbra + 1e-9), 0.0, 1.0));
    // equatorial (x = RA 0h, z = RA 6h, y = pole) -> world: columns = the images of the equatorial axes
    auto axis = [&](double ra, double dec) { float alt; return horizontal(Equatorial{ra, dec, 1.0}, alt); };
    const Vec3 ex = axis(0.0, 0.0), ez = axis(3.14159265358979323846 / 2, 0.0), ey = axis(0.0, 3.14159265358979323846 / 2);
    s.equatorialToWorld = {ex.x, ey.x, ez.x, ex.y, ey.y, ez.y, ex.z, ey.z, ez.z};
    return s;
}

} // namespace macro
