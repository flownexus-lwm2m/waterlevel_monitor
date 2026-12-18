#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#
"""Hydrostatic water level from the pressure below the surface and the air pressure."""

from dataclasses import dataclass

GRAVITY = 9.80665  # m/s²
WATER_DENSITY = 1000.0  # kg/m³


@dataclass(frozen=True)
class Level:
    depth_m: float
    fill_percent: float
    volume_l: float


def depth_m(water_kpa: float, air_kpa: float, *, sensor_offset_m: float) -> float:
    """Water column above the tank bottom; the sensor sits sensor_offset_m above it."""
    column = (water_kpa - air_kpa) * 1000.0 / (WATER_DENSITY * GRAVITY)
    return max(0.0, column) + sensor_offset_m


def level(water_kpa: float, air_kpa: float, config) -> Level:
    """Level of a tank; config has height_m, capacity_l and sensor_offset_m (a Tank)."""
    depth = min(
        depth_m(water_kpa, air_kpa, sensor_offset_m=config.sensor_offset_m),
        config.height_m,
    )
    fill = 100.0 * depth / config.height_m
    return Level(depth, fill, config.capacity_l * fill / 100.0)


def zero_offset_pa(water_kpa: float, air_kpa: float, current_offset_pa: float = 0.0) -> float:
    """Pressure offset (42769/0/2, Pa) that aligns water_kpa with air_kpa in air."""
    return round(current_offset_pa + (air_kpa - water_kpa) * 1000.0, 1)
