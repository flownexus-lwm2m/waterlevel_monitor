#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#
"""Tanks in the scope of a request, with the values of their assigned endpoints."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timedelta

from core.events import site_topic
from django.db import transaction
from django.db.models import (
    Avg,
    DateTimeField,
    Exists,
    F,
    Func,
    Max,
    Min,
    OuterRef,
    Q,
    QuerySet,
    Value,
)
from django.urls import reverse
from django.utils import timezone
from django.utils.http import urlencode
from fleet.metrics import STALE_AFTER
from sensordata.models import Endpoint, LatestResource, Resource
from sensordata.services import Capability, Principal, Reachability, reachability
from ui.views import ALL_SITES_KEY

from .calculations import Level, level
from .models import Tank

PRESSURE_OBJECT = 3323
TEMPERATURE_OBJECT = 3303
HUMIDITY_OBJECT = 3304
SENSOR_VALUE = 5700
WATER_INSTANCE = 0
AIR_INSTANCE = 1
CONFIG_OBJECT = 42769
PRESSURE_OFFSET_RESOURCE = 2
# Sampling and report interval: seconds on the device, minutes in the UI.
REPORT_INTERVAL_RESOURCE = 1
INTERVAL_RESOURCES = (0, REPORT_INTERVAL_RESOURCE)
INTERVAL_MAX_MIN = 1440
# A shorter report interval shows a battery warning.
SHORT_REPORT_INTERVAL_S = 600
DEVICE_OBJECT = 3
POWER_SOURCE_VOLTAGE = 7
BATTERY_LEVEL = 9
CONN_MON_OBJECT = 4
RADIO_SIGNAL_STRENGTH = 2
LOW_BATTERY_PERCENT = 20
# Used until the device reports the air pressure (3323/1).
STANDARD_AIR_KPA = 101.325
# Sensor tolerance (about 3 cm of water) before the pressure warning shows.
WATER_BELOW_AIR_TOLERANCE_PA = 300.0


@dataclass
class TankState:
    """A tank row and the latest values of its endpoint; endpoint is None if unassigned."""

    config: Tank
    endpoint: Endpoint | None
    reachability: Reachability | None
    water_kpa: float | None = None
    air_kpa: float | None = None
    temperature_c: float | None = None
    air_temperature_c: float | None = None
    humidity_rh: float | None = None
    battery_percent: int | None = None
    battery_mv: int | None = None
    signal_dbm: int | None = None
    updated_at: datetime | None = None
    level: Level | None = None
    level_at: datetime | None = None

    @property
    def pk(self) -> int:
        return self.config.pk

    @property
    def name(self) -> str:
        return self.config.name

    @property
    def air_estimated(self) -> bool:
        return self.air_kpa is None

    @property
    def pressure_diff_pa(self) -> float | None:
        if self.water_kpa is None or self.air_kpa is None:
            return None
        return (self.water_kpa - self.air_kpa) * 1000.0

    @property
    def water_below_air(self) -> bool:
        diff = self.pressure_diff_pa
        return diff is not None and round(diff, 1) < -WATER_BELOW_AIR_TOLERANCE_PA

    @property
    def battery_v(self) -> float | None:
        return None if self.battery_mv is None else self.battery_mv / 1000.0

    @property
    def battery_low(self) -> bool:
        return self.battery_percent is not None and self.battery_percent <= LOW_BATTERY_PERCENT

    @property
    def tone(self) -> str:
        if self.level is None:
            return "unknown"
        return "error" if self.level.fill_percent < self.config.low_threshold_percent else "ok"

    @property
    def gauge(self) -> dict[str, str]:
        """SVG coordinates of the water and the low mark in the 100 × 140 tank drawing."""
        top, inner = 12.0, 116.0
        fill = self.level.fill_percent if self.level else 0.0
        height = inner * fill / 100.0
        low = top + inner * (1.0 - self.config.low_threshold_percent / 100.0)
        return {"y": f"{top + inner - height:.1f}", "height": f"{height:.1f}", "low": f"{low:.1f}"}


def scope_sites(request) -> list:
    """The selected site, or all sites of the user in the all-sites scope."""
    if getattr(request, "current_site_key", None) == ALL_SITES_KEY:
        return list(getattr(request, "available_sites", []))
    site = getattr(request, "site", None)
    return [site] if site is not None else []


def scope_endpoints(request, capability: Capability = Capability.READ) -> QuerySet[Endpoint]:
    """Endpoints of the scope sites that the user has the capability for."""
    endpoints = Principal.for_user(request.user).endpoints(capability)
    return endpoints.filter(site__in=scope_sites(request))


def scope_tanks(request) -> QuerySet[Tank]:
    return Tank.objects.filter(site__in=scope_sites(request)).select_related("site", "endpoint")


def tank_endpoints(endpoints: QuerySet[Endpoint]) -> QuerySet[Endpoint]:
    """Endpoints that report the water pressure (3323/0/5700)."""
    return endpoints.filter(_reports_pressure()).select_related("site").order_by("endpoint")


def _reports_pressure():
    return Exists(
        LatestResource.objects.filter(
            endpoint=OuterRef("pk"),
            resource_type__object_id=PRESSURE_OBJECT,
            resource_type__resource_id=SENSOR_VALUE,
            instance_id=WATER_INSTANCE,
        )
    )


def unassigned_endpoints(request) -> QuerySet[Endpoint]:
    """Endpoints of the scope that report the water pressure and have no tank in their site."""
    return tank_endpoints(scope_endpoints(request)).exclude(waterlevel_tank__site=F("site"))


def assignable_endpoints(request, site) -> QuerySet[Endpoint]:
    """Endpoints of the site, the ones that report the water pressure first."""
    return (
        scope_endpoints(request)
        .filter(site=site)
        .annotate(reports_pressure=_reports_pressure())
        .order_by("-reports_pressure", "endpoint")
    )


@transaction.atomic
def add_tank(site, name: str, endpoint: Endpoint | None) -> Tank:
    """A new tank; another tank that had the endpoint loses it."""
    if endpoint is not None:
        Tank.objects.filter(endpoint=endpoint).update(endpoint=None)
    return Tank.objects.create(site=site, name=name, endpoint=endpoint)


@transaction.atomic
def assign(tank: Tank, endpoint: Endpoint | None) -> None:
    """Assign the endpoint to the tank; another tank that had it loses it."""
    if endpoint is not None:
        Tank.objects.filter(endpoint=endpoint).exclude(pk=tank.pk).update(endpoint=None)
    tank.endpoint = endpoint
    tank.save(update_fields=["endpoint", "updated_at"])


def _latest(endpoints) -> dict[int, dict[tuple[int, int], tuple[float, datetime]]]:
    rows = LatestResource.objects.filter(
        endpoint__in=endpoints,
        resource_type__object_id__in=(PRESSURE_OBJECT, TEMPERATURE_OBJECT, HUMIDITY_OBJECT),
        resource_type__resource_id=SENSOR_VALUE,
        resource_instance_id=-1,
    ).values_list(
        "endpoint_id", "resource_type__object_id", "instance_id", "float_value", "timestamp_created"
    )
    found: dict[int, dict[tuple[int, int], tuple[float, datetime]]] = {}
    for endpoint_id, object_id, instance_id, value, when in rows:
        if value is not None:
            found.setdefault(endpoint_id, {})[(object_id, instance_id)] = (value, when)
    return found


def _device_values(endpoints) -> dict[int, dict[tuple[int, int], int]]:
    spec = (
        Q(
            resource_type__object_id=DEVICE_OBJECT,
            resource_type__resource_id=BATTERY_LEVEL,
            resource_instance_id=-1,
        )
        | Q(
            resource_type__object_id=DEVICE_OBJECT,
            resource_type__resource_id=POWER_SOURCE_VOLTAGE,
            resource_instance_id=0,
        )
        | Q(
            resource_type__object_id=CONN_MON_OBJECT,
            resource_type__resource_id=RADIO_SIGNAL_STRENGTH,
            resource_instance_id=-1,
        )
    )
    rows = (
        LatestResource.objects.filter(
            endpoint__in=endpoints, instance_id=0, int_value__isnull=False
        )
        .filter(spec)
        .values_list(
            "endpoint_id", "resource_type__object_id", "resource_type__resource_id", "int_value"
        )
    )
    found: dict[int, dict[tuple[int, int], int]] = {}
    for endpoint_id, object_id, resource_id, value in rows:
        found.setdefault(endpoint_id, {})[(object_id, resource_id)] = value
    return found


def load_tanks(tanks, endpoints: QuerySet[Endpoint]) -> list[TankState]:
    """Tank states; an endpoint counts only if it is in endpoints and in the site of the tank."""
    tanks = list(tanks)
    allowed = set(
        endpoints.filter(pk__in=[t.endpoint_id for t in tanks if t.endpoint_id]).values_list(
            "pk", flat=True
        )
    )
    assigned = {
        t.pk: t.endpoint
        for t in tanks
        if t.endpoint_id in allowed and t.endpoint.site_id == t.site_id
    }
    endpoint_ids = [e.pk for e in assigned.values()]
    latest = _latest(endpoint_ids)
    device_vals = _device_values(endpoint_ids)
    states = []
    for tank in tanks:
        endpoint = assigned.get(tank.pk)
        if endpoint is None:
            states.append(TankState(config=tank, endpoint=None, reachability=None))
            continue
        values = latest.get(endpoint.pk, {})
        dev = device_vals.get(endpoint.pk, {})
        water = values.get((PRESSURE_OBJECT, WATER_INSTANCE))
        air = values.get((PRESSURE_OBJECT, AIR_INSTANCE))
        temperature = values.get((TEMPERATURE_OBJECT, WATER_INSTANCE))
        air_temperature = values.get((TEMPERATURE_OBJECT, AIR_INSTANCE))
        humidity = values.get((HUMIDITY_OBJECT, 0))
        state = TankState(
            config=tank,
            endpoint=endpoint,
            reachability=reachability(endpoint),
            water_kpa=water[0] if water else None,
            air_kpa=air[0] if air else None,
            temperature_c=temperature[0] if temperature else None,
            air_temperature_c=air_temperature[0] if air_temperature else None,
            humidity_rh=humidity[0] if humidity else None,
            battery_percent=dev.get((DEVICE_OBJECT, BATTERY_LEVEL)),
            battery_mv=dev.get((DEVICE_OBJECT, POWER_SOURCE_VOLTAGE)),
            signal_dbm=dev.get((CONN_MON_OBJECT, RADIO_SIGNAL_STRENGTH)),
            updated_at=max((v[1] for v in values.values()), default=None),
        )
        if water:
            state.level = level(water[0], air[0] if air else STANDARD_AIR_KPA, tank)
            state.level_at = water[1]
        states.append(state)
    return states


def fill_levels(endpoints) -> list[float]:
    """Fill level in percent of each tank whose endpoint is in endpoints, like a path metric.

    Tanks without a water pressure value newer than fleet.metrics.STALE_AFTER are left out.
    """
    tanks = Tank.objects.filter(endpoint__in=endpoints, endpoint__site=F("site")).select_related(
        "endpoint"
    )
    since = timezone.now() - STALE_AFTER
    return [
        t.level.fill_percent
        for t in load_tanks(tanks, endpoints)
        if t.level and t.level_at and t.level_at >= since
    ]


def device_config(endpoint: Endpoint) -> dict[int, LatestResource]:
    """Latest reported values of the sampler configuration object (42769/0)."""
    rows = LatestResource.objects.filter(
        endpoint=endpoint, resource_type__object_id=CONFIG_OBJECT, instance_id=0
    ).select_related("resource_type")
    return {row.resource_type.resource_id: row for row in rows}


@dataclass(frozen=True)
class Source:
    """One LwM2M resource of the tank endpoint and the Resource column of its values."""

    object_id: int
    instance_id: int
    resource_id: int
    field: str = "float_value"


WATER_PRESSURE = Source(PRESSURE_OBJECT, WATER_INSTANCE, SENSOR_VALUE)
AIR_PRESSURE = Source(PRESSURE_OBJECT, AIR_INSTANCE, SENSOR_VALUE)
WATER_TEMPERATURE = Source(TEMPERATURE_OBJECT, WATER_INSTANCE, SENSOR_VALUE)
AIR_TEMPERATURE = Source(TEMPERATURE_OBJECT, AIR_INSTANCE, SENSOR_VALUE)
HUMIDITY = Source(HUMIDITY_OBJECT, 0, SENSOR_VALUE)
BATTERY = Source(DEVICE_OBJECT, 0, BATTERY_LEVEL, "int_value")
SIGNAL_STRENGTH = Source(CONN_MON_OBJECT, 0, RADIO_SIGNAL_STRENGTH, "int_value")


def _rows(endpoint: Endpoint, source: Source, start: datetime, end: datetime):
    return Resource.objects.filter(
        endpoint=endpoint,
        resource_type__object_id=source.object_id,
        resource_type__resource_id=source.resource_id,
        instance_id=source.instance_id,
        resource_instance_id=-1,
        timestamp_created__gte=start,
        timestamp_created__lt=end,
        **{f"{source.field}__isnull": False},
    ).order_by()


def value_count(endpoint: Endpoint, source: Source, start: datetime, end: datetime) -> int:
    return _rows(endpoint, source, start, end).count()


def value_series(
    endpoint: Endpoint, source: Source, start: datetime, end: datetime
) -> list[tuple[datetime, float]]:
    """Values in [start, end), oldest first."""
    rows = _rows(endpoint, source, start, end).order_by("timestamp_created")
    return [
        (when, float(value)) for when, value in rows.values_list("timestamp_created", source.field)
    ]


def value_buckets(
    endpoint: Endpoint, source: Source, start: datetime, end: datetime, width: timedelta
) -> list[tuple[datetime, float, float, float]]:
    """(middle, mean, min, max) of each time_bucket of width from start."""
    bucket = Func(
        Value(width),
        F("timestamp_created"),
        Value(start, output_field=DateTimeField()),
        function="time_bucket",
        output_field=DateTimeField(),
    )
    rows = (
        _rows(endpoint, source, start, end)
        .annotate(bucket=bucket)
        .values("bucket")
        .annotate(mean=Avg(source.field), low=Min(source.field), high=Max(source.field))
        .order_by("bucket")
        .values_list("bucket", "mean", "low", "high")
    )
    return [
        (when + width / 2, float(mean), float(low), float(high)) for when, mean, low, high in rows
    ]


def last_value(endpoint: Endpoint, source: Source, start: datetime, end: datetime):
    """The newest (time, value) in [start, end), or None."""
    row = (
        _rows(endpoint, source, start, end)
        .order_by("-timestamp_created")
        .values_list("timestamp_created", source.field)
        .first()
    )
    return (row[0], float(row[1])) if row else None


def live_url(request) -> str:
    """The /events/ URL for data and registration changes in the scope, or ""."""
    site_ids = [site.id for site in scope_sites(request)]
    topics = [site_topic(site_id, kind) for site_id in site_ids for kind in ("data", "endpoints")]
    if not topics:
        return ""
    return f"{reverse('events')}?{urlencode({'topics': ','.join(topics[:64])})}"
