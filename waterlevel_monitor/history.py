#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#
"""History of a tank value as an SVG polyline, drawn like the flownexus history chart."""

from __future__ import annotations

import math
from bisect import bisect_right
from collections.abc import Callable
from dataclasses import dataclass
from datetime import datetime, timedelta

from django.utils.formats import number_format
from django.utils.translation import gettext_lazy as _

from .calculations import level
from .tanks import (
    AIR_PRESSURE,
    BATTERY,
    STANDARD_AIR_KPA,
    WATER_PRESSURE,
    WATER_TEMPERATURE,
    Source,
    last_value,
    value_count,
    value_series,
)

WIDTH = 600
HEIGHT = 160
PAD = 4
MAX_POINTS = 200


@dataclass(frozen=True)
class Metric:
    label: str
    source: Source
    unit: str
    decimals: int
    derived: bool = False

    def format(self, value: float) -> str:
        return f"{number_format(value, self.decimals)} {self.unit}"


# Fill level is derived from the water and air pressure; the others are stored values.
METRICS = {
    "fill": Metric(_("Fill level"), WATER_PRESSURE, "%", 1, derived=True),
    "temperature": Metric(_("Water temperature"), WATER_TEMPERATURE, "°C", 1),
    "water_pressure": Metric(_("Water pressure"), WATER_PRESSURE, "kPa", 2),
    "air_pressure": Metric(_("Air pressure"), AIR_PRESSURE, "kPa", 2),
    "battery": Metric(_("Battery"), BATTERY, "%", 0),
}
DEFAULT_METRIC = "fill"


@dataclass(frozen=True)
class Sample:
    x: float
    y: float
    value: str
    time: datetime


@dataclass(frozen=True)
class HistoryChart:
    label: str
    points: str
    area: str
    minimum: str
    maximum: str
    latest: str
    start: datetime
    end: datetime
    count: int
    shown: int
    dot: tuple[float, float]
    samples: tuple[Sample, ...]
    gridlines: tuple[float, ...] = (float(PAD), HEIGHT / 2, float(HEIGHT - PAD))
    viewbox: str = f"0 0 {WIDTH} {HEIGHT}"

    @property
    def downsampled(self) -> bool:
        return self.shown < self.count


def fill_series(water, air, config) -> list[tuple[datetime, float]]:
    """Fill level per water sample, with the newest air pressure at or before it."""
    air_times = [when for when, _ in air]
    series = []
    for when, water_kpa in water:
        index = bisect_right(air_times, when) - 1
        if index >= 0:
            air_kpa = air[index][1]
        else:
            air_kpa = air[0][1] if air else STANDARD_AIR_KPA
        series.append((when, level(water_kpa, air_kpa, config).fill_percent))
    return series


def bucket_width(start: datetime, end: datetime, count: int) -> timedelta | None:
    """time_bucket width that leaves at most MAX_POINTS points, or None to keep every value."""
    if count <= MAX_POINTS:
        return None
    return timedelta(seconds=max(1, math.ceil((end - start).total_seconds() / MAX_POINTS)))


def _fill(endpoint, config, start, end, width):
    water = value_series(endpoint, WATER_PRESSURE, start, end, width)
    air = value_series(endpoint, AIR_PRESSURE, start, end, width)
    latest_at, latest_water = last_value(endpoint, WATER_PRESSURE, start, end)
    latest_air = last_value(endpoint, AIR_PRESSURE, start, end)
    latest = level(latest_water, latest_air[1] if latest_air else STANDARD_AIR_KPA, config)
    return fill_series(water, air, config), latest_at, latest.fill_percent


def history_chart(
    endpoint,
    config,
    start: datetime,
    end: datetime,
    metric: str = DEFAULT_METRIC,
    scale: tuple[float, float] | None = None,
) -> HistoryChart | None:
    """Metric values in [start, end); more than MAX_POINTS are bucketed in the database."""
    spec = METRICS[metric]
    count = value_count(endpoint, spec.source, start, end)
    if not count:
        return None
    width = bucket_width(start, end, count)
    if spec.derived:
        shown, latest_at, latest = _fill(endpoint, config, start, end, width)
    else:
        shown = value_series(endpoint, spec.source, start, end, width)
        latest_at, latest = last_value(endpoint, spec.source, start, end)
    if width is not None and shown and latest_at > shown[-1][0]:
        shown = [*shown, (latest_at, latest)]
    return _chart(spec.label, shown, latest_at, latest, count, spec.format, scale)


def scale_y(value: float, low: float, high: float) -> float:
    if high == low:
        return HEIGHT / 2
    return PAD + (HEIGHT - 2 * PAD) * (1 - (value - low) / (high - low))


def _chart(
    label, shown, latest_at, latest, count, fmt: Callable[[float], str], scale=None
) -> HistoryChart:
    values = [value for _, value in shown]
    low, high = min(values), max(values)
    bottom, top = scale or (low, high)
    first, last = shown[0][0], shown[-1][0]
    span = (last - first).total_seconds()

    def y(value: float) -> float:
        return scale_y(value, bottom, top)

    coords = []
    samples = []
    for when, value in shown:
        x = WIDTH * (when - first).total_seconds() / span if span else float(WIDTH)
        coords.append((x, y(value)))
        samples.append(Sample(x, y(value), fmt(value), when))
    if len(coords) == 1:
        coords = [(0.0, coords[0][1]), (float(WIDTH), coords[0][1])]
    base = float(HEIGHT - PAD)
    area = [*coords, (coords[-1][0], base), (coords[0][0], base)]
    return HistoryChart(
        label=str(label),
        points=" ".join(f"{px:.1f},{py:.1f}" for px, py in coords),
        area=" ".join(f"{px:.1f},{py:.1f}" for px, py in area),
        minimum=fmt(low),
        maximum=fmt(high),
        latest=fmt(latest),
        start=shown[0][0],
        end=latest_at,
        count=count,
        shown=len(shown),
        dot=coords[-1],
        samples=tuple(samples),
    )
