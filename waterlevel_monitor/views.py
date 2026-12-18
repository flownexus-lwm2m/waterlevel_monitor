#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from dataclasses import dataclass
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

from .forms import AssignForm, DeviceWriteForm, TankConfigForm, TankCreateForm
from .history import DEFAULT_METRIC, METRICS, history_chart, scale_y
from .models import Tank
from .tanks import (
    CONFIG_OBJECT,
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


@dataclass(frozen=True)
class HistoryRange:
    key: str
    start: datetime
    end: datetime
    first_day: date | None = None
    last_day: date | None = None
    error: str = ""


def _history_range(request) -> HistoryRange:
    """The selected preset, or the whole days from..to in the profile time zone (custom)."""
    now = timezone.now()
    key = request.GET.get("range", DEFAULT_RANGE)
    if key != CUSTOM_RANGE:
        key = key if key in RANGES else DEFAULT_RANGE
        return HistoryRange(key, now - RANGES[key][0], now)
    zone = get_zone(profile_time_zone(request)) or UTC
    today = now.astimezone(zone).date()
    try:
        first = date.fromisoformat(request.GET.get("from", ""))
        last = date.fromisoformat(request.GET.get("to", ""))
    except ValueError:
        first, last = today - timedelta(days=6), today
    if first > last:
        return HistoryRange(key, now, now, first, last, _("The start must be before the end."))
    start = datetime.combine(first, time.min, zone)
    end = datetime.combine(last + timedelta(days=1), time.min, zone)
    return HistoryRange(key, start, end, first, last)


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


@site_member_required
def index(request):
    tanks = load_tanks(scope_tanks(request), scope_endpoints(request))
    can_manage = _can_manage(request)
    now = timezone.now()
    trend_start = now - RANGES[DEFAULT_RANGE][0]
    context = {
        "cards": [
            (
                tank,
                history_chart(tank.endpoint, tank.config, trend_start, now, scale=(0, 100))
                if tank.endpoint
                else None,
                f"{scale_y(tank.config.low_threshold_percent, 0, 100):.1f}",
            )
            for tank in tanks
        ],
        "unassigned": list(unassigned_endpoints(request)) if can_manage else [],
        "can_manage": can_manage,
        "live_url": live_url(request),
        "nav": "tanks",
    }
    return render(request, "waterlevel_monitor/index.html", context)


def _device_rows(endpoint):
    reported = device_config(endpoint)
    types = ResourceType.objects.filter(object_id=CONFIG_OBJECT).order_by("resource_id")
    return [{"type": rt, "reported": reported.get(rt.resource_id)} for rt in types if rt.writable]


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
    if period.key == CUSTOM_RANGE and period.first_day and period.last_day:
        days = {"from": period.first_day.isoformat(), "to": period.last_day.isoformat()}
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
        "water_pressure": tank.water_kpa,
        "air_pressure": tank.air_kpa,
        "battery": tank.battery_percent,
    }
    return [
        {
            "key": key,
            "label": label,
            "href": href,
            "active": key == selected,
            "value": None if values[key] is None else METRICS[key].format(values[key]),
        }
        for key, label, href in metrics
    ]


def _detail(request, tank, *, config_form=None, status=200):
    period = _history_range(request)
    metric = request.GET.get("metric", DEFAULT_METRIC)
    metric = metric if metric in METRICS else DEFAULT_METRIC
    endpoint = tank.endpoint
    show = endpoint is not None and not period.error
    ranges, metrics = _history_links(request, period, metric)
    context = {
        "tank": tank,
        "chart": history_chart(endpoint, tank.config, period.start, period.end, metric)
        if show
        else None,
        "ranges": ranges,
        "tiles": _tiles(tank, metrics, metric),
        "selected_metric": metric,
        "metric_label": METRICS[metric].label,
        "selected_range": period.key,
        "period": period,
        "can_operate": _can_manage(request),
        "config_form": config_form or TankConfigForm(instance=tank.config),
        "device_rows": _device_rows(endpoint) if endpoint else [],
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
    path = f"/{CONFIG_OBJECT}/0/{form.cleaned_data['resource']}"
    principal = services.Principal.for_user(request.user)
    try:
        services.queue_write(principal, tank.endpoint.endpoint, path, form.cleaned_data["value"])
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
        return redirect("waterlevel:index")
    messages.success(request, _("Tank %(name)s added.") % {"name": tank.name})
    return redirect("waterlevel:detail", pk=tank.pk)
