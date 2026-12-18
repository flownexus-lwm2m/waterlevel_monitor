#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#
"""History of a tank value as a ui.charts spec, drawn by the flownexus chart layer."""

from __future__ import annotations

import math
from bisect import bisect_right
from dataclasses import dataclass
from datetime import datetime, timedelta

from django.utils.formats import number_format
from django.utils.translation import gettext as _
from django.utils.translation import gettext_lazy
from ui.charts import LINE, Chart, Series, epoch, with_gaps

from .calculations import level
from .tanks import (
    AIR_PRESSURE,
    AIR_TEMPERATURE,
    BATTERY,
    HUMIDITY,
    SIGNAL_STRENGTH,
    STANDARD_AIR_KPA,
    WATER_PRESSURE,
    WATER_TEMPERATURE,
    Source,
    last_value,
    value_buckets,
    value_count,
    value_series,
)

MAX_POINTS = 800
PERCENT = (0.0, 100.0)

# (time, value, min, max); min and max equal the value unless the row is a bucket.
Row = tuple[datetime, float, float, float]


@dataclass(frozen=True)
class Metric:
    label: str
    source: Source
    unit: str
    decimals: int
    derived: bool = False
    y_range: tuple[float, float] | None = None
    optional: bool = False

    def format(self, value: float) -> str:
        return f"{number_format(value, self.decimals)} {self.unit}"


# Fill level is derived from the water and air pressure; the others are stored values.
METRICS = {
    "fill": Metric(
        gettext_lazy("Fill level"), WATER_PRESSURE, "%", 1, derived=True, y_range=PERCENT
    ),
    "temperature": Metric(gettext_lazy("Water temperature"), WATER_TEMPERATURE, "°C", 1),
    "air_temperature": Metric(gettext_lazy("Air temperature"), AIR_TEMPERATURE, "°C", 1),
    "humidity": Metric(
        gettext_lazy("Air humidity"), HUMIDITY, "%RH", 1, y_range=PERCENT, optional=True
    ),
    "water_pressure": Metric(gettext_lazy("Water pressure"), WATER_PRESSURE, "kPa", 2),
    "air_pressure": Metric(gettext_lazy("Air pressure"), AIR_PRESSURE, "kPa", 2),
    "battery": Metric(gettext_lazy("Battery"), BATTERY, "%", 0, y_range=PERCENT),
    "signal": Metric(gettext_lazy("Signal strength"), SIGNAL_STRENGTH, "dBm", 0, optional=True),
}
DEFAULT_METRIC = "fill"


@dataclass(frozen=True)
class HistoryChart:
    chart: Chart
    minimum: str
    maximum: str
    latest: str
    start: datetime
    end: datetime
    count: int
    shown: int
    bucketed: bool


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


def _rows(endpoint, source, start, end, width) -> list[Row]:
    if width is None:
        return [(when, v, v, v) for when, v in value_series(endpoint, source, start, end)]
    return value_buckets(endpoint, source, start, end, width)


def _fill(endpoint, config, start, end, width) -> tuple[list[Row], tuple[datetime, float]]:
    """Fill level rows; a bucket's min and max come from the min and max water pressure."""
    water = _rows(endpoint, WATER_PRESSURE, start, end, width)
    air = [r[:2] for r in _rows(endpoint, AIR_PRESSURE, start, end, width)]
    if width is None:
        rows = [(t, v, v, v) for t, v in fill_series([r[:2] for r in water], air, config)]
    else:
        columns = [fill_series([(r[0], r[i]) for r in water], air, config) for i in (1, 2, 3)]
        rows = [
            (when, value, low, high)
            for (when, value), (_t1, low), (_t2, high) in zip(*columns, strict=True)
        ]
    latest_at, latest_water = last_value(endpoint, WATER_PRESSURE, start, end)
    latest_air = last_value(endpoint, AIR_PRESSURE, start, end)
    latest = level(latest_water, latest_air[1] if latest_air else STANDARD_AIR_KPA, config)
    return rows, (latest_at, latest.fill_percent)


def history_chart(
    endpoint,
    config,
    start: datetime,
    end: datetime,
    metric: str = DEFAULT_METRIC,
    zoom: str = "",
) -> HistoryChart | None:
    """Metric values in [start, end); past MAX_POINTS the mean per bucket with a min/max band."""
    spec = METRICS[metric]
    count = value_count(endpoint, spec.source, start, end)
    if not count:
        return None
    width = bucket_width(start, end, count)
    if spec.derived:
        rows, (latest_at, latest) = _fill(endpoint, config, start, end, width)
    else:
        rows = _rows(endpoint, spec.source, start, end, width)
        latest_at, latest = last_value(endpoint, spec.source, start, end)
    columns = [[r[1] for r in rows]]
    if width is not None:
        columns += [[r[2] for r in rows], [r[3] for r in rows]]
    x, columns = with_gaps(
        [epoch(r[0]) for r in rows], columns, 3 * width.total_seconds() if width else None
    )
    minimum = spec.format(min(r[2] for r in rows))
    maximum = spec.format(max(r[3] for r in rows))
    chart = Chart(
        kind=LINE,
        x=x,
        series=[Series(str(spec.label), columns[0])],
        label=_("%(name)s from %(low)s to %(high)s, latest %(latest)s")
        % {"name": spec.label, "low": minimum, "high": maximum, "latest": spec.format(latest)},
        unit=spec.unit,
        decimals=spec.decimals,
        low=columns[1] if width else None,
        high=columns[2] if width else None,
        x_range=(epoch(min(start, rows[0][0])), epoch(max(end, latest_at))),
        y_range=spec.y_range,
        zoom=zoom,
    )
    return HistoryChart(
        chart=chart,
        minimum=minimum,
        maximum=maximum,
        latest=spec.format(latest),
        start=rows[0][0],
        end=latest_at,
        count=count,
        shown=len(rows),
        bucketed=width is not None,
    )
