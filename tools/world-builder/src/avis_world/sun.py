"""The sun's position from time and place (04a §8, the manifest's ``drives[].sun``).

NOAA's solar position equations (after Meeus): good to about 0.01° in elevation between 1800 and 2100,
far below what baked shadows need. Azimuth is from north through east (0 … 360°), elevation above the
horizon (−90 … 90°), without refraction.
"""

from __future__ import annotations

import math


def sun_position(unix_time_ns: int, latitude_deg: float, longitude_deg: float) -> tuple[float, float]:
    """(azimuth_deg, elevation_deg) of the sun at a UTC time (nanoseconds since 1970) and place."""
    julian_day = unix_time_ns / 86_400e9 + 2_440_587.5
    century = (julian_day - 2_451_545.0) / 36_525.0

    mean_longitude = (280.46646 + century * (36_000.76983 + century * 0.0003032)) % 360.0
    mean_anomaly = 357.52911 + century * (35_999.05029 - 0.0001537 * century)
    eccentricity = 0.016708634 - century * (0.000042037 + 0.0000001267 * century)
    anomaly = math.radians(mean_anomaly)
    centre = (math.sin(anomaly) * (1.914602 - century * (0.004817 + 0.000014 * century))
              + math.sin(2 * anomaly) * (0.019993 - 0.000101 * century) + math.sin(3 * anomaly) * 0.000289)
    true_longitude = mean_longitude + centre
    omega = 125.04 - 1934.136 * century
    apparent_longitude = true_longitude - 0.00569 - 0.00478 * math.sin(math.radians(omega))
    mean_obliquity = 23.0 + (26.0 + (21.448 - century * (46.815 + century * (0.00059 - century * 0.001813))) / 60.0) / 60.0
    obliquity = math.radians(mean_obliquity + 0.00256 * math.cos(math.radians(omega)))
    declination = math.asin(math.sin(obliquity) * math.sin(math.radians(apparent_longitude)))

    y = math.tan(obliquity / 2) ** 2
    longitude_rad = math.radians(mean_longitude)
    equation_of_time = 4.0 * math.degrees(
        y * math.sin(2 * longitude_rad) - 2 * eccentricity * math.sin(anomaly)
        + 4 * eccentricity * y * math.sin(anomaly) * math.cos(2 * longitude_rad)
        - 0.5 * y * y * math.sin(4 * longitude_rad) - 1.25 * eccentricity * eccentricity * math.sin(2 * anomaly))

    minutes = (unix_time_ns / 60e9) % 1440.0
    true_solar_time = (minutes + equation_of_time + 4.0 * longitude_deg) % 1440.0
    hour_angle = math.radians(true_solar_time / 4.0 - 180.0)
    latitude = math.radians(latitude_deg)

    cos_zenith = (math.sin(latitude) * math.sin(declination)
                  + math.cos(latitude) * math.cos(declination) * math.cos(hour_angle))
    zenith = math.acos(max(-1.0, min(1.0, cos_zenith)))
    azimuth = math.degrees(math.atan2(math.sin(hour_angle),
                                      math.cos(hour_angle) * math.sin(latitude) - math.tan(declination) * math.cos(latitude)))
    return (azimuth + 180.0) % 360.0, 90.0 - math.degrees(zenith)
