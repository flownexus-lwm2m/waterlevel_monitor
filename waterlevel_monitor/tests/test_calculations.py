#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from datetime import UTC, datetime, timedelta

import pytest

from waterlevel_monitor.calculations import GRAVITY, depth_m, level, zero_offset_pa
from waterlevel_monitor.history import MAX_POINTS, bucket_width, fill_series
from waterlevel_monitor.models import Tank

AIR = 101.325


def water_kpa(depth: float) -> float:
    return AIR + GRAVITY * depth


def test_depth_from_pressure_difference():
    assert depth_m(water_kpa(1.25), AIR, sensor_offset_m=0.0) == pytest.approx(1.25)


def test_depth_adds_sensor_offset_and_ignores_negative_column():
    assert depth_m(AIR - 0.5, AIR, sensor_offset_m=0.1) == pytest.approx(0.1)


def test_level_fill_and_volume():
    config = Tank(height_m=2.0, capacity_l=5000.0)
    result = level(water_kpa(1.0), AIR, config)
    assert result.fill_percent == pytest.approx(50.0)
    assert result.volume_l == pytest.approx(2500.0)
    assert level(water_kpa(3.0), AIR, config).fill_percent == pytest.approx(100.0)


def test_fill_series_uses_newest_air_pressure_before_each_sample():
    config = Tank(height_m=2.0)
    t0 = datetime(2026, 1, 1, tzinfo=UTC)
    water = [(t0, water_kpa(1.0)), (t0 + timedelta(minutes=2), water_kpa(1.0) + 1.0)]
    air = [(t0 - timedelta(minutes=1), AIR), (t0 + timedelta(minutes=1), AIR + 1.0)]
    series = fill_series(water, air, config)
    assert [round(value, 6) for _, value in series] == [50.0, 50.0]


def test_bucket_width_keeps_at_most_max_points():
    start = datetime(2026, 1, 1, tzinfo=UTC)
    end = start + timedelta(days=365)
    assert bucket_width(start, end, MAX_POINTS) is None
    width = bucket_width(start, end, MAX_POINTS + 1)
    assert (end - start) / width <= MAX_POINTS


def test_zero_offset_pa_aligns_water_with_air_and_keeps_existing_offset():
    assert zero_offset_pa(98.40, 98.93) == pytest.approx(530.0)
    assert zero_offset_pa(98.95, 98.93, current_offset_pa=530.0) == pytest.approx(510.0)
