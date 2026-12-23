#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from dataclasses import dataclass, replace
from datetime import UTC, date, datetime, time, timedelta

from core.timezones import get_zone, profile_time_zone
from django.contrib import messages
from django.core.exceptions import PermissionDenied
from django.db import IntegrityError
from django.http import Http404
from django.shortcuts import get_object_or_404, redirect, render
from django.utils import timezone
from django.utils.http import urlencode
from django.utils.translation import gettext as _
from django.utils.translation import gettext_lazy
from django.views.decorators.http import require_POST
from sensordata import services
from sensordata.errors import InvalidRequest, NotFound
from sensordata.errors import PermissionDenied as ServicePermissionDenied
from sensordata.models import ResourceType
from ui.access import Role, has_site_role, site_member_required
from ui.views import ALL_SITES_KEY

from .calculations import zero_offset_pa as calc_zero_offset_pa
from .forms import AssignForm, DeviceWriteForm, TankConfigForm, TankCreateForm
from .history import DEFAULT_METRIC, METRICS, history_chart
from .models import Tank
from .tanks import (
    CONFIG_OBJECT,
    INTERVAL_MAX_MIN,
    INTERVAL_RESOURCES,
    PRESSURE_OFFSET_RESOURCE,
    REPORT_INTERVAL_RESOURCE,
    SHORT_REPORT_INTERVAL_S,
    add_tank,
    assign,
    assignable_endpoints,
    device_config,
    live_url,
    load_tanks,
    scope_endpoints,
    scope_tanks,
    unassigned_endpoints,
)

RANGES = {
    "6h": (timedelta(hours=6), gettext_lazy("6 hours"), gettext_lazy("6 h")),
    "24h": (timedelta(hours=24), gettext_lazy("24 hours"), gettext_lazy("24 h")),
    "7d": (timedelta(days=7), gettext_lazy("7 days"), gettext_lazy("7 d")),
    "30d": (timedelta(days=30), gettext_lazy("30 days"), gettext_lazy("30 d")),
    "1y": (timedelta(days=365), gettext_lazy("1 year"), gettext_lazy("1 y")),
}
DEFAULT_RANGE = "24h"
CUSTOM_RANGE = "custom"
RANGE_FORM_ID = "wl-range-form"
SHORT_REPORT_WARNING = gettext_lazy("A report interval below 10 minutes shortens the battery life.")


@dataclass(frozen=True)
class HistoryRange:
    key: str
    start: datetime
    end: datetime
    from_value: str = ""
    to_value: str = ""
    error: str = ""


def _instant(value: datetime) -> str:
    return value.isoformat(timespec="seconds")


def _bound(text: str, zone, *, end: bool) -> datetime:
    """A datetime-local value in zone, or a whole day (its end is the next midnight)."""
    if "T" not in text:
        day = date.fromisoformat(text) + timedelta(days=1 if end else 0)
        return datetime.combine(day, time.min, zone)
    value = datetime.fromisoformat(text)
    return value if value.tzinfo else value.replace(tzinfo=zone)


def _history_range(request) -> HistoryRange:
    """The selected preset, or from..to (local times, instants or whole days) in tz.

    ui.js sends local times of the display zone with tz, as for ui/partials/period_filter.html;
    without tz, the profile zone (else UTC) applies. from_value/to_value are instants.
    """
    now = timezone.now()
    key = request.GET.get("range", DEFAULT_RANGE)
    if key != CUSTOM_RANGE:
        key = key if key in RANGES else DEFAULT_RANGE
        return HistoryRange(key, now - RANGES[key][0], now)
    display = get_zone(profile_time_zone(request)) or UTC
    zone = get_zone(request.GET.get("tz")) or display
    try:
        start = _bound(request.GET.get("from", ""), zone, end=False)
        end = _bound(request.GET.get("to", ""), zone, end=True)
    except ValueError:
        today = now.astimezone(display).date()
        start = datetime.combine(today - timedelta(days=6), time.min, display)
        end = datetime.combine(today + timedelta(days=1), time.min, display)
    values = (_instant(start), _instant(end))
    if start >= end:
        return HistoryRange(key, now, now, *values, _("The start must be before the end."))
    return HistoryRange(key, start, end, *values)


def _zoom_out_url(period: HistoryRange, metric: str) -> str:
    """The custom range three times as wide around its middle, ending at the latest now."""
    if period.key != CUSTOM_RANGE or period.error:
        return ""
    span = max(period.end - period.start, timedelta(minutes=1))
    start, end = period.start - span, min(timezone.now(), period.end + span)
    if end <= start:
        return ""
    return _query(
        range=CUSTOM_RANGE,
        metric="" if metric == DEFAULT_METRIC else metric,
        **{"from": _instant(start), "to": _instant(end)},
    )


def _can_manage(request) -> bool:
    """Operators of the selected site manage its tanks; the all-sites scope is read-only."""
    if getattr(request, "current_site_key", None) == ALL_SITES_KEY:
        return False
    return getattr(request, "site", None) is not None and has_site_role(request, Role.OPERATOR)


def _require_manage(request):
    if not _can_manage(request):
        raise PermissionDenied


def _tank_or_404(request, pk):
    tank = get_object_or_404(scope_tanks(request), pk=pk)
    return load_tanks([tank], scope_endpoints(request))[0]


def _managed_tank_or_404(request, pk) -> Tank:
    _require_manage(request)
    return get_object_or_404(Tank, pk=pk, site=request.site)


def _card(tank, start, end):
    """The tank with its 24 h fill trend and the sparkline spec of it."""
    trend = history_chart(tank.endpoint, tank.config, start, end) if tank.endpoint else None
    if trend is None:
        return tank, None, None
    label = _("Fill level in the last 24 hours, from %(low)s to %(high)s") % {
        "low": trend.minimum,
        "high": trend.maximum,
    }
    return tank, trend, replace(trend.chart, label=label)


@site_member_required
def index(request):
    tanks = load_tanks(scope_tanks(request), scope_endpoints(request))
    now = timezone.now()
    trend_start = now - RANGES[DEFAULT_RANGE][0]
    context = {
        "cards": [_card(tank, trend_start, now) for tank in tanks],
        "live_url": live_url(request),
        "nav": "tanks",
    }
    return render(request, "waterlevel_monitor/index.html", context)


def _query(**params) -> str:
    return "?" + urlencode({key: value for key, value in params.items() if value})


def _history_links(request, period, metric):
    """Period links that keep the metric, and metric links that keep the period."""
    keep_metric = "" if metric == DEFAULT_METRIC else metric
    presets = [(key, short, label) for key, (_delta, label, short) in RANGES.items()]
    ranges = [
        (key, short, label, _query(range=key, metric=keep_metric))
        for key, short, label in [*presets, (CUSTOM_RANGE, _("Custom"), _("Custom range"))]
    ]
    days = {}
    if period.key == CUSTOM_RANGE and not period.error:
        days = {"from": period.from_value, "to": period.to_value}
    metrics = [
        (
            key,
            spec.label,
            _query(range=period.key, metric="" if key == DEFAULT_METRIC else key, **days),
        )
        for key, spec in METRICS.items()
    ]
    return ranges, metrics


def _tiles(tank, metrics, selected):
    """Current value of each history metric; a tile selects its chart."""
    values = {
        "fill": tank.level.fill_percent if tank.level else None,
        "temperature": tank.temperature_c,
        "air_temperature": tank.air_temperature_c,
        "humidity": tank.humidity_rh,
        "water_pressure": tank.water_kpa,
        "air_pressure": tank.air_kpa,
        "battery": tank.battery_percent,
        "signal": tank.signal_dbm,
    }
    tiles = []
    for key, label, href in metrics:
        spec = METRICS[key]
        value = values[key]
        if spec.optional and value is None and key != selected:
            continue
        tiles.append(
            {
                "key": key,
                "label": label,
                "href": href,
                "active": key == selected,
                "value": None if value is None else spec.format(value),
            }
        )
    return tiles


def _current_offset_pa(reported: dict) -> float:
    row = reported.get(PRESSURE_OFFSET_RESOURCE)
    if row is None:
        return 0.0
    value = row.get_value()
    return float(value) if value is not None else 0.0


def _suggested_zero_offset_pa(tank, reported: dict) -> float | None:
    if tank.water_kpa is None or tank.air_kpa is None:
        return None
    return calc_zero_offset_pa(tank.water_kpa, tank.air_kpa, _current_offset_pa(reported))


RESOURCE_LABELS = {
    0: gettext_lazy("Sampling Interval"),
    REPORT_INTERVAL_RESOURCE: gettext_lazy("Report Interval"),
    PRESSURE_OFFSET_RESOURCE: gettext_lazy("Pressure Zero Offset"),
}


def _is_short_report(resource_id: int, seconds) -> bool:
    return resource_id == REPORT_INTERVAL_RESOURCE and seconds < SHORT_REPORT_INTERVAL_S


def _device_row(rt: ResourceType, reported) -> dict:
    value = reported.get_value() if reported else None
    row = {
        "type": rt,
        "label": RESOURCE_LABELS.get(rt.resource_id, rt.name),
        "reported": reported,
        "value": value,
        "units": rt.units,
    }
    if rt.resource_id in INTERVAL_RESOURCES:
        row["units"] = "min"
        row["max"] = INTERVAL_MAX_MIN
        if value is not None:
            row["value"] = f"{round(value / 60, 2):g}"
            if _is_short_report(rt.resource_id, value):
                row["warning"] = SHORT_REPORT_WARNING
    return row


def _interval_seconds(text: str) -> int | None:
    try:
        minutes = int(text)
    except ValueError:
        return None
    return minutes * 60 if 1 <= minutes <= INTERVAL_MAX_MIN else None


def _detail(request, tank, *, config_form=None, status=200):
    period = _history_range(request)
    metric = request.GET.get("metric", DEFAULT_METRIC)
    metric = metric if metric in METRICS else DEFAULT_METRIC
    endpoint = tank.endpoint
    show = endpoint is not None and not period.error
    ranges, metrics = _history_links(request, period, metric)
    reported = device_config(endpoint) if endpoint else {}
    device_rows = (
        [
            _device_row(rt, reported.get(rt.resource_id))
            for rt in ResourceType.objects.filter(object_id=CONFIG_OBJECT).order_by("resource_id")
            if rt.writable
        ]
        if endpoint
        else []
    )
    has_offset_resource = any(
        row["type"].resource_id == PRESSURE_OFFSET_RESOURCE for row in device_rows
    )
    context = {
        "tank": tank,
        "chart": history_chart(
            endpoint, tank.config, period.start, period.end, metric, zoom=f"#{RANGE_FORM_ID}"
        )
        if show
        else None,
        "zoom_out_url": _zoom_out_url(period, metric),
        "ranges": ranges,
        "tiles": _tiles(tank, metrics, metric),
        "selected_metric": metric,
        "metric_label": METRICS[metric].label,
        "selected_range": period.key,
        "period": period,
        "can_operate": _can_manage(request),
        "config_form": config_form or TankConfigForm(instance=tank.config),
        "device_rows": device_rows,
        "zero_offset_pa": _suggested_zero_offset_pa(tank, reported)
        if endpoint and has_offset_resource
        else None,
        "live_url": live_url(request),
        "nav": "tanks",
    }
    return render(request, "waterlevel_monitor/detail.html", context, status=status)


@site_member_required
def detail(request, pk):
    # After a site switch the tank of the previous site is out of scope: show the tank list.
    if not scope_tanks(request).filter(pk=pk).exists():
        return redirect("waterlevel:index")
    return _detail(request, _tank_or_404(request, pk))


@site_member_required
@require_POST
def update_config(request, pk):
    tank = _managed_tank_or_404(request, pk)
    form = TankConfigForm(request.POST, instance=tank)
    if not form.is_valid():
        # is_valid() writes the rejected values onto the instance; render the stored ones.
        return _detail(request, _tank_or_404(request, pk), config_form=form, status=400)
    form.save()
    messages.success(request, _("Tank settings saved."))
    return redirect("waterlevel:detail", pk=pk)


@site_member_required
@require_POST
def write_device(request, pk):
    _require_manage(request)
    tank = _tank_or_404(request, pk)
    if tank.endpoint is None:
        raise Http404
    form = DeviceWriteForm(request.POST)
    if not form.is_valid():
        messages.error(request, _("Enter a value."))
        return redirect("waterlevel:detail", pk=pk)
    resource, value = form.cleaned_data["resource"], form.cleaned_data["value"]
    if resource in INTERVAL_RESOURCES:
        value = _interval_seconds(value)
        if value is None:
            messages.error(
                request,
                _("Enter whole minutes from 1 to %(max)s.") % {"max": INTERVAL_MAX_MIN},
            )
            return redirect("waterlevel:detail", pk=pk)
    path = f"/{CONFIG_OBJECT}/0/{resource}"
    principal = services.Principal.for_user(request.user)
    try:
        services.queue_write(principal, tank.endpoint.endpoint, path, value)
    except (ServicePermissionDenied, NotFound) as exc:
        raise PermissionDenied from exc
    except InvalidRequest as exc:
        messages.error(request, "; ".join(exc.errors.values()))
    else:
        messages.success(
            request,
            _("Write to %(path)s queued. The device applies it when it is online.")
            % {"path": path},
        )
        if _is_short_report(resource, value):
            messages.warning(request, SHORT_REPORT_WARNING)
    return redirect("waterlevel:detail", pk=pk)


@site_member_required
@require_POST
def zero_offset(request, pk):
    _require_manage(request)
    tank = _tank_or_404(request, pk)
    if tank.endpoint is None:
        raise Http404
    reported = device_config(tank.endpoint)
    offset = _suggested_zero_offset_pa(tank, reported)
    if offset is None:
        messages.error(request, _("Both water and air pressure are needed to zero the offset."))
        return redirect("waterlevel:detail", pk=pk)
    path = f"/{CONFIG_OBJECT}/0/{PRESSURE_OFFSET_RESOURCE}"
    principal = services.Principal.for_user(request.user)
    try:
        services.queue_write(principal, tank.endpoint.endpoint, path, offset)
    except (ServicePermissionDenied, NotFound) as exc:
        raise PermissionDenied from exc
    except InvalidRequest as exc:
        messages.error(request, "; ".join(exc.errors.values()))
    else:
        messages.success(
            request,
            _(
                "Pressure offset %(offset)s Pa queued for %(path)s. "
                "The device applies it when it is online."
            )
            % {"offset": offset, "path": path},
        )
    return redirect("waterlevel:detail", pk=pk)


def _manage(request, *, create_form=None, status=200):
    can_manage = _can_manage(request)
    tanks = list(scope_tanks(request))
    if can_manage:
        endpoints = assignable_endpoints(request, request.site)
        rows = [
            {
                "tank": tank,
                "form": AssignForm(
                    endpoints=endpoints,
                    initial={"endpoint": tank.endpoint_id},
                    prefix=f"tank-{tank.pk}",
                ),
            }
            for tank in tanks
        ]
        create_form = create_form or TankCreateForm(endpoints=endpoints)
    else:
        rows = [{"tank": tank, "form": None} for tank in tanks]
    context = {
        "rows": rows,
        "unassigned": list(unassigned_endpoints(request)) if can_manage else [],
        "create_form": create_form if can_manage else None,
        "can_manage": can_manage,
        "nav": "manage",
    }
    return render(request, "waterlevel_monitor/manage.html", context, status=status)


@site_member_required
def manage(request):
    return _manage(request)


@site_member_required
@require_POST
def create_tank(request):
    _require_manage(request)
    form = TankCreateForm(request.POST, endpoints=assignable_endpoints(request, request.site))
    if not form.is_valid():
        return _manage(request, create_form=form, status=400)
    tank = add_tank(request.site, form.cleaned_data["name"], form.cleaned_data["endpoint"])
    messages.success(request, _("Tank %(name)s added.") % {"name": tank.name})
    return redirect("waterlevel:manage")


@site_member_required
@require_POST
def assign_tank(request, pk):
    tank = _managed_tank_or_404(request, pk)
    form = AssignForm(
        request.POST, endpoints=assignable_endpoints(request, request.site), prefix=f"tank-{pk}"
    )
    if not form.is_valid():
        messages.error(request, _("Select a device of this site."))
        return redirect("waterlevel:manage")
    endpoint = form.cleaned_data["endpoint"]
    assign(tank, endpoint)
    if endpoint is None:
        messages.success(request, _("%(tank)s has no device now.") % {"tank": tank.name})
    else:
        messages.success(
            request,
            _("%(tank)s uses %(endpoint)s now.") % {"tank": tank.name, "endpoint": endpoint},
        )
    return redirect("waterlevel:manage")


@site_member_required
@require_POST
def delete_tank(request, pk):
    tank = _managed_tank_or_404(request, pk)
    tank.delete()
    messages.success(
        request,
        _("Tank %(name)s deleted. The values of its device stay stored.") % {"name": tank.name},
    )
    return redirect("waterlevel:manage")


@site_member_required
@require_POST
def adopt(request, endpoint_pk):
    _require_manage(request)
    endpoint = get_object_or_404(unassigned_endpoints(request), pk=endpoint_pk)
    try:
        tank = add_tank(request.site, endpoint.endpoint, endpoint)
    except IntegrityError:
        messages.info(request, _("Another tank uses this device now."))
        return redirect("waterlevel:manage")
    messages.success(request, _("Tank %(name)s added.") % {"name": tank.name})
    return redirect("waterlevel:detail", pk=tank.pk)
