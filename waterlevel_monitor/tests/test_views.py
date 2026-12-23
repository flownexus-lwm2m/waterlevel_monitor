#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from datetime import timedelta
from importlib.metadata import version

import pytest
from django.apps import apps
from django.contrib.auth import get_user_model
from django.urls import reverse
from django.utils import timezone
from django.utils.translation import gettext, override
from fleet import metrics
from sensordata.models import (
    Endpoint,
    EndpointOperation,
    LatestResource,
    Resource,
    ResourceType,
    Site,
    SiteMembership,
)
from ui import customer_apps

from waterlevel_monitor.calculations import GRAVITY
from waterlevel_monitor.history import MAX_POINTS, history_chart
from waterlevel_monitor.models import Tank

pytestmark = pytest.mark.django_db

AIR = 101.325


def water_kpa(depth: float) -> float:
    return AIR + 1000.0 * GRAVITY * depth / 1000.0


@pytest.fixture
def site():
    return Site.objects.create(name="Plant")


@pytest.fixture
def resource_types():
    def rt(object_id, resource_id, name, data_type="FLOAT", operations="R", units=""):
        return ResourceType.objects.update_or_create(
            object_id=object_id,
            resource_id=resource_id,
            defaults={
                "name": name,
                "data_type": data_type,
                "operations": operations,
                "units": units,
            },
        )[0]

    return {
        "pressure": rt(3323, 5700, "Sensor Value", units="kPa"),
        "temperature": rt(3303, 5700, "Sensor Value", units="Cel"),
        "humidity": rt(3304, 5700, "Sensor Value", units="%RH"),
        "sampling": rt(42769, 0, "Sampling Interval", "UNSIGNED_INTEGER", "RW", "s"),
        "report": rt(42769, 1, "Report Interval", "UNSIGNED_INTEGER", "RW", "s"),
        "offset": rt(42769, 2, "Pressure Zero Offset", "FLOAT", "RW", "Pa"),
        "battery": rt(3, 9, "Battery Level", "INTEGER", "R", "%"),
        "voltage": rt(3, 7, "Power Source Voltage", "INTEGER", "R", "mV"),
        "signal": rt(4, 2, "Radio Signal Strength", "INTEGER", "R", "dBm"),
    }


def make_device(site, resource_types, name="tank-1", depth=1.0):
    """An endpoint with water depths 0.8, 0.9 and depth m, air pressure and temperatures."""
    endpoint = Endpoint.objects.create(endpoint=name, site=site, registered=True)
    now = timezone.now()
    pressure = resource_types["pressure"]
    temperature = resource_types["temperature"]
    for minutes, value in ((30, 0.8), (20, 0.9), (10, depth)):
        when = now - timedelta(minutes=minutes)
        Resource.objects.create(
            endpoint=endpoint,
            resource_type=pressure,
            instance_id=0,
            float_value=water_kpa(value),
            timestamp_created=when,
        )
        Resource.objects.create(
            endpoint=endpoint,
            resource_type=pressure,
            instance_id=1,
            float_value=AIR,
            timestamp_created=when,
        )
        Resource.objects.create(
            endpoint=endpoint,
            resource_type=temperature,
            instance_id=1,
            float_value=18.2,
            timestamp_created=when,
        )
    latest = now - timedelta(minutes=10)
    for rt, instance, value in (
        (pressure, 0, water_kpa(depth)),
        (pressure, 1, AIR),
        (temperature, 0, 12.5),
        (temperature, 1, 18.2),
    ):
        LatestResource.objects.create(
            endpoint=endpoint,
            resource_type=rt,
            instance_id=instance,
            float_value=value,
            timestamp_created=latest,
        )
    for rt, value in ((resource_types["sampling"], 120), (resource_types["battery"], 15)):
        LatestResource.objects.create(
            endpoint=endpoint,
            resource_type=rt,
            instance_id=0,
            int_value=value,
            timestamp_created=latest,
        )
    return endpoint


@pytest.fixture
def device(site, resource_types):
    return make_device(site, resource_types)


@pytest.fixture
def tank(site, device):
    return Tank.objects.create(site=site, endpoint=device, name="North tank")


def member(site, role, username):
    user = get_user_model().objects.create_user(username, password="pw")
    SiteMembership.objects.create(user=user, site=site, role=role)
    return user


@pytest.fixture
def operator(site):
    return member(site, SiteMembership.Role.OPERATOR, "operator")


@pytest.fixture
def viewer(site):
    return member(site, SiteMembership.Role.VIEWER, "viewer")


def test_app_is_discovered_and_mounted():
    config = apps.get_app_config("waterlevel_monitor")
    assert config in customer_apps.installed()
    assert reverse("waterlevel:index") == "/apps/waterlevel/"


def test_index_shows_tank_level(client, viewer, tank):
    client.force_login(viewer)
    response = client.get(reverse("waterlevel:index"))
    assert response.status_code == 200
    content = response.content.decode()
    assert "North tank" in content
    assert "50.0 %" in content
    assert "12.5 °C" in content
    assert "18.2 °C" in content
    assert '<span class="wl-battery-low">15 % (low)</span>' in content
    assert "Unassigned pressure devices" not in content
    assert "waterlevel_monitor/theme.css" in content
    assert f"site.{tank.site_id}.data" in content


def test_sidebar_shows_app_version(client, viewer):
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:index")).content.decode()
    assert f"Waterlevel Monitor v{version('waterlevel-monitor')}</div>" in content


def test_index_hides_tanks_of_other_sites(client, viewer, tank):
    other = Site.objects.create(name="Other")
    tank.site = other
    tank.save()
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:index")).content.decode()
    assert "North tank" not in content


def test_manage_lists_unassigned_pressure_devices_apart(client, operator, device):
    client.force_login(operator)
    index_content = client.get(reverse("waterlevel:index")).content.decode()
    assert "Unassigned pressure devices" not in index_content
    assert "50.0 %" not in index_content
    manage_content = client.get(reverse("waterlevel:manage")).content.decode()
    assert "Unassigned pressure devices" in manage_content
    assert "tank-1" in manage_content
    assert reverse("waterlevel:adopt", args=[device.pk]) in manage_content


def test_viewer_does_not_see_unassigned_devices(client, viewer, device):
    client.force_login(viewer)
    for url in (reverse("waterlevel:index"), reverse("waterlevel:manage")):
        content = client.get(url).content.decode()
        assert "Unassigned pressure devices" not in content


def test_adopting_a_device_of_a_moved_tank_creates_one_tank(client, operator, site, device):
    old = Tank.objects.create(site=Site.objects.create(name="Old"), endpoint=device, name="Old")
    client.force_login(operator)
    client.post(reverse("waterlevel:adopt", args=[device.pk]))
    old.refresh_from_db()
    assert old.endpoint is None
    assert Tank.objects.get(site=site).endpoint == device


def test_operator_adopts_unassigned_device(client, operator, device):
    client.force_login(operator)
    response = client.post(reverse("waterlevel:adopt", args=[device.pk]))
    tank = Tank.objects.get()
    assert response.status_code == 302
    assert response.url == reverse("waterlevel:detail", args=[tank.pk])
    assert (tank.name, tank.endpoint, tank.site) == ("tank-1", device, device.site)
    assert client.post(reverse("waterlevel:adopt", args=[device.pk])).status_code == 404


def test_operator_creates_tank_before_device_connects(client, operator, site):
    client.force_login(operator)
    response = client.post(reverse("waterlevel:create_tank"), {"name": "Cistern"})
    assert response.status_code == 302
    tank = Tank.objects.get()
    assert (tank.name, tank.site, tank.endpoint) == ("Cistern", site, None)
    assert "Cistern" in client.get(reverse("waterlevel:index")).content.decode()
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert "No device assigned" in content
    assert "data-ui-chart" not in content


def test_reassigning_a_device_keeps_the_tank_settings(client, operator, site, resource_types, tank):
    tank.height_m = 4.0
    tank.save()
    spare = make_device(site, resource_types, name="tank-2", depth=0.5)
    client.force_login(operator)
    url = reverse("waterlevel:assign", args=[tank.pk])
    assert client.post(url, {f"tank-{tank.pk}-endpoint": spare.pk}).status_code == 302
    tank.refresh_from_db()
    assert (tank.endpoint, tank.height_m) == (spare, 4.0)
    content = client.get(reverse("waterlevel:index")).content.decode()
    assert "12.5 %" in content
    assert "Unassigned pressure devices" not in content
    manage_content = client.get(reverse("waterlevel:manage")).content.decode()
    assert "Unassigned pressure devices" in manage_content


def test_assigning_a_device_removes_it_from_its_old_tank(client, operator, site, tank, device):
    other = Tank.objects.create(site=site, name="South tank")
    client.force_login(operator)
    client.post(
        reverse("waterlevel:assign", args=[other.pk]), {f"tank-{other.pk}-endpoint": device.pk}
    )
    tank.refresh_from_db()
    other.refresh_from_db()
    assert (tank.endpoint, other.endpoint) == (None, device)


def test_operator_unassigns_and_deletes_tank(client, operator, tank, device):
    client.force_login(operator)
    client.post(reverse("waterlevel:assign", args=[tank.pk]), {f"tank-{tank.pk}-endpoint": ""})
    tank.refresh_from_db()
    assert tank.endpoint is None
    assert client.post(reverse("waterlevel:delete", args=[tank.pk])).status_code == 302
    assert not Tank.objects.exists()
    assert Endpoint.objects.filter(pk=device.pk).exists()


def test_devices_of_other_sites_cannot_be_assigned(client, operator, resource_types, tank, device):
    foreign = make_device(Site.objects.create(name="Other"), resource_types, name="foreign")
    client.force_login(operator)
    client.post(
        reverse("waterlevel:assign", args=[tank.pk]), {f"tank-{tank.pk}-endpoint": foreign.pk}
    )
    tank.refresh_from_db()
    assert tank.endpoint == device
    assert client.post(reverse("waterlevel:adopt", args=[foreign.pk])).status_code == 404


def test_tank_hides_a_device_that_moved_to_another_site(client, viewer, tank, device):
    device.site = Site.objects.create(name="Other")
    device.save()
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:index")).content.decode()
    assert "North tank" in content
    assert "50.0 %" not in content
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert "No device assigned" in content


def test_detail_shows_chart_and_device_config(client, viewer, tank):
    client.force_login(viewer)
    response = client.get(reverse("waterlevel:detail", args=[tank.pk]))
    assert response.status_code == 200
    content = response.content.decode()
    assert "data-ui-chart" in content
    assert "Air temperature" in content
    assert "18.2 °C" in content
    assert "Sampling Interval (min)" in content
    assert 'max="1440" step="1" required value="2"' in content
    assert "tank-1" in content
    assert "disabled" in content


def test_detail_shows_air_temperature_history(client, viewer, tank):
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    content = client.get(url, {"metric": "air_temperature"}).content.decode()
    assert "data-ui-chart" in content
    assert "18.2 °C" in content
    assert 'href="?range=24h&amp;metric=air_temperature" aria-current="true"' in content


def test_detail_hides_optional_tiles_when_not_reported(client, viewer, tank):
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert "Air humidity" not in content
    assert "Signal strength" not in content
    assert "wl-tiles-wide" not in content


def test_detail_shows_optional_thingy91_telemetry_and_history(
    client, viewer, tank, device, resource_types
):
    now = timezone.now()
    for minutes, rh, rsrp in ((30, 52.0, -95), (20, 53.5, -93), (10, 54.5, -92)):
        when = now - timedelta(minutes=minutes)
        Resource.objects.create(
            endpoint=device,
            resource_type=resource_types["humidity"],
            instance_id=0,
            float_value=rh,
            timestamp_created=when,
        )
        Resource.objects.create(
            endpoint=device,
            resource_type=resource_types["signal"],
            instance_id=0,
            int_value=rsrp,
            timestamp_created=when,
        )
    latest = now - timedelta(minutes=10)
    LatestResource.objects.create(
        endpoint=device,
        resource_type=resource_types["humidity"],
        instance_id=0,
        float_value=54.5,
        timestamp_created=latest,
    )
    LatestResource.objects.create(
        endpoint=device,
        resource_type=resource_types["voltage"],
        instance_id=0,
        resource_instance_id=0,
        int_value=3920,
        timestamp_created=latest,
    )
    LatestResource.objects.create(
        endpoint=device,
        resource_type=resource_types["signal"],
        instance_id=0,
        int_value=-92,
        timestamp_created=latest,
    )
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    content = client.get(url).content.decode()
    assert "wl-tiles-wide" in content
    assert "Air humidity" in content
    assert "54.5 %RH" in content
    assert "3.92 V" in content
    assert "Signal strength" in content
    assert "-92 dBm" in content
    for metric_key, expected in (("humidity", "54.5 %RH"), ("signal", "-92 dBm")):
        chart_page = client.get(url, {"metric": metric_key}).content.decode()
        assert "data-ui-chart" in chart_page
        assert expected in chart_page


def test_detail_warns_when_water_pressure_is_below_air_pressure(
    client, operator, tank, device, resource_types
):
    LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"], instance_id=0
    ).update(float_value=98.40)
    LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"], instance_id=1
    ).update(float_value=98.93)
    client.force_login(operator)
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert "Water pressure is below air pressure" in content
    assert "98.40 kPa" in content
    assert "98.93 kPa" in content
    assert "Zero offset (530.0 Pa)…" in content
    assert 'id="wl-zero-dialog"' in content
    assert "Only continue when the water sensor is out of the water" in content


@pytest.mark.parametrize(("water_kpa", "warns"), [(101.0, False), (100.99, True)])
def test_detail_warns_only_above_the_pressure_tolerance(
    client, viewer, tank, device, resource_types, water_kpa, warns
):
    pressure = LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"]
    )
    pressure.filter(instance_id=0).update(float_value=water_kpa)
    pressure.filter(instance_id=1).update(float_value=101.3)
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert ("Water pressure is below air pressure" in content) is warns


@pytest.mark.parametrize("key", ["6h", "24h", "7d", "30d", "1y"])
def test_detail_shows_history_of_each_preset(client, viewer, tank, key):
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:detail", args=[tank.pk]), {"range": key}).content
    assert b"data-ui-chart" in content
    assert f'href="?range={key}" aria-current="true"'.encode() in content


def test_custom_range_selects_whole_days(client, viewer, tank):
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    today = timezone.localdate().isoformat()
    content = client.get(url, {"range": "custom", "from": today, "to": today}).content
    assert b"data-ui-chart" in content
    assert f'name="from" value="{today}T00:00:00'.encode() in content
    past = client.get(url, {"range": "custom", "from": "2020-01-01", "to": "2020-01-31"}).content
    assert b"data-ui-chart" not in past
    assert b"No values in this period" in past


def test_custom_range_rejects_end_before_start(client, viewer, tank):
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    content = client.get(url, {"range": "custom", "from": "2026-02-01", "to": "2026-01-01"}).content
    assert b"The start must be before the end." in content
    assert b"data-ui-chart" not in content


def test_long_history_is_bucketed_in_the_database(tank, device, resource_types):
    now = timezone.now()
    Resource.objects.bulk_create(
        Resource(
            endpoint=device,
            resource_type=resource_types["pressure"],
            instance_id=0,
            float_value=water_kpa(1.0),
            timestamp_created=now - timedelta(days=300, minutes=i),
        )
        for i in range(MAX_POINTS * 2)
    )
    chart = history_chart(device, tank, now - timedelta(days=365), now)
    assert chart.count == MAX_POINTS * 2 + 3
    assert chart.shown <= MAX_POINTS + 1
    assert chart.bucketed
    assert chart.latest == "50.0 %"
    spec = chart.chart.spec()
    assert spec["band"] is not None
    assert spec["yRange"] == [0.0, 100.0]
    values = spec["series"][0]["values"]
    assert values[0] is None and values[-1] is None
    assert None in values[1:-1]


def test_short_history_has_every_value_and_no_band(tank, device):
    now = timezone.now()
    chart = history_chart(device, tank, now - timedelta(days=1), now, "water_pressure")
    spec = chart.chart.spec()
    assert not chart.bucketed
    assert spec["band"] is None
    assert spec["yRange"] is None
    assert spec["unit"] == "kPa"
    values = [v for v in spec["series"][0]["values"] if v is not None]
    assert len(values) == chart.count == 3
    assert values[-1] == pytest.approx(water_kpa(1.0))


def test_custom_range_takes_zoomed_datetimes_and_offers_zoom_out(client, viewer, tank):
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    now = timezone.now().astimezone(timezone.get_fixed_timezone(0)).replace(tzinfo=None)
    start = (now - timedelta(hours=1)).isoformat(timespec="seconds")
    end = (now + timedelta(minutes=1)).isoformat(timespec="seconds")
    response = client.get(url, {"range": "custom", "from": start, "to": end, "tz": "UTC"})
    content = response.content.decode()
    assert 'id="wl-range-form"' in content
    assert "&quot;zoom&quot;:&quot;#wl-range-form&quot;" in content
    assert "Zoom out" in content
    assert "data-ui-chart" in content


def test_custom_range_reads_local_times_in_tz(client, viewer, tank):
    client.force_login(viewer)
    url = reverse("waterlevel:detail", args=[tank.pk])
    params = {"range": "custom", "from": "2026-01-01T00:00:00", "tz": "Europe/Berlin"}
    content = client.get(url, {**params, "to": "2026-01-02T00:00:00"}).content.decode()
    assert 'name="from" value="2026-01-01T00:00:00+01:00"' in content
    assert "range=custom&amp;from=2025-12-31T00%3A00%3A00%2B01%3A00" in content
    short = client.get(url, {**params, "to": "2026-01-01T00:00:05"}).content.decode()
    assert "range=custom&amp;from=2025-12-31T23%3A59%3A00%2B01%3A00" in short


def test_fill_metric_skips_stale_tanks(tank, device):
    from waterlevel_monitor.tanks import fill_levels

    assert fill_levels(Endpoint.objects.all()) == [pytest.approx(50.0)]
    LatestResource.objects.filter(endpoint=device).update(
        timestamp_created=timezone.now() - timedelta(days=8)
    )
    assert fill_levels(Endpoint.objects.all()) == []


def test_preset_range_keeps_the_zoom_form_hidden(client, viewer, tank):
    client.force_login(viewer)
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert 'id="wl-range-form"' in content
    assert "Zoom out" not in content


def test_operator_saves_tank_settings(client, operator, tank):
    client.force_login(operator)
    url = reverse("waterlevel:update_config", args=[tank.pk])
    data = {
        "name": "Big tank",
        "height_m": "4",
        "capacity_l": "8000",
        "sensor_offset_m": "0",
        "low_threshold_percent": "30",
    }
    assert client.post(url, data).status_code == 302
    tank.refresh_from_db()
    assert tank.height_m == 4.0
    content = client.get(reverse("waterlevel:index")).content.decode()
    assert "Big tank" in content
    assert "25.0 %" in content


def test_invalid_tank_settings_return_errors(client, operator, tank):
    client.force_login(operator)
    url = reverse("waterlevel:update_config", args=[tank.pk])
    response = client.post(url, {"height_m": "0"})
    assert response.status_code == 400
    tank.refresh_from_db()
    assert tank.height_m == 2.0


def test_sensor_height_must_be_below_tank_height(client, operator, tank):
    client.force_login(operator)
    url = reverse("waterlevel:update_config", args=[tank.pk])
    data = {
        "name": "North tank",
        "height_m": "1",
        "capacity_l": "1000",
        "sensor_offset_m": "1",
        "low_threshold_percent": "20",
    }
    response = client.post(url, data)
    assert response.status_code == 400
    assert "The sensor height must be below the tank height." in response.content.decode()
    tank.refresh_from_db()
    assert tank.height_m == 2.0


def test_viewer_cannot_change_tanks(client, viewer, tank, device):
    client.force_login(viewer)
    posts = [
        (reverse("waterlevel:update_config", args=[tank.pk]), {}),
        (reverse("waterlevel:write_device", args=[tank.pk]), {"resource": "0", "value": "5"}),
        (reverse("waterlevel:zero_offset", args=[tank.pk]), {}),
        (reverse("waterlevel:create_tank"), {"name": "x"}),
        (reverse("waterlevel:assign", args=[tank.pk]), {}),
        (reverse("waterlevel:delete", args=[tank.pk]), {}),
        (reverse("waterlevel:adopt", args=[device.pk]), {}),
    ]
    for url, data in posts:
        assert client.post(url, data).status_code == 403, url
    assert Tank.objects.get().endpoint == device
    assert not EndpointOperation.objects.exists()
    content = client.get(reverse("waterlevel:manage")).content.decode()
    assert "North tank" in content
    assert "You need the Operator role" in content


def test_operator_queues_device_write(client, operator, tank, django_capture_on_commit_callbacks):
    client.force_login(operator)
    url = reverse("waterlevel:write_device", args=[tank.pk])
    with django_capture_on_commit_callbacks():
        response = client.post(url, {"resource": "0", "value": "5"})
    assert response.status_code == 302
    operation = EndpointOperation.objects.get()
    assert operation.resource_type.object_id == 42769
    assert operation.int_value == 300


@pytest.mark.parametrize(("minutes", "warns"), [(9, True), (10, False)])
def test_short_report_interval_warns_about_battery_life(
    client, operator, tank, device, resource_types, minutes, warns
):
    warning = "A report interval below 10 minutes shortens the battery life."
    client.force_login(operator)
    response = client.post(
        reverse("waterlevel:write_device", args=[tank.pk]),
        {"resource": "1", "value": str(minutes)},
        follow=True,
    )
    assert EndpointOperation.objects.get().int_value == minutes * 60
    assert (warning in response.content.decode()) is warns

    LatestResource.objects.create(
        endpoint=device,
        resource_type=resource_types["report"],
        instance_id=0,
        int_value=minutes * 60,
        timestamp_created=timezone.now(),
    )
    content = client.get(reverse("waterlevel:detail", args=[tank.pk])).content.decode()
    assert (warning in content) is warns


@pytest.mark.parametrize("value", ["-1", "0", "0.5", "1441", "abc"])
def test_invalid_device_write_is_rejected(client, operator, tank, value):
    client.force_login(operator)
    url = reverse("waterlevel:write_device", args=[tank.pk])
    client.post(url, {"resource": "0", "value": value})
    assert not EndpointOperation.objects.exists()


def test_operator_zeros_pressure_offset(
    client, operator, tank, device, resource_types, django_capture_on_commit_callbacks
):
    LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"], instance_id=0
    ).update(float_value=98.40)
    LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"], instance_id=1
    ).update(float_value=98.93)
    LatestResource.objects.create(
        endpoint=device,
        resource_type=resource_types["offset"],
        instance_id=0,
        float_value=100.0,
        timestamp_created=timezone.now(),
    )
    client.force_login(operator)
    with django_capture_on_commit_callbacks():
        response = client.post(reverse("waterlevel:zero_offset", args=[tank.pk]))
    assert response.status_code == 302
    operation = EndpointOperation.objects.get()
    assert (operation.resource_type.object_id, operation.resource_type.resource_id) == (42769, 2)
    assert operation.float_value == pytest.approx(630.0)


def test_zero_offset_requires_both_pressures(client, operator, tank, device, resource_types):
    LatestResource.objects.filter(
        endpoint=device, resource_type=resource_types["pressure"], instance_id=1
    ).delete()
    client.force_login(operator)
    response = client.post(reverse("waterlevel:zero_offset", args=[tank.pk]))
    assert response.status_code == 302
    assert not EndpointOperation.objects.exists()


def test_fleet_metric_reports_fill_levels_of_tanks(site, resource_types, tank):
    make_device(site, resource_types, name="unassigned")
    metric = next(m for m in metrics.registered() if m.key == "waterlevel_fill")
    values = metric.source(Endpoint.objects.all())
    assert values == [pytest.approx(50.0)]


def test_german_catalog_is_loaded():
    with override("de"):
        assert gettext("Fill level") == "Füllstand"
        assert gettext("Air temperature") == "Lufttemperatur"
        assert gettext("Air humidity") == "Luftfeuchtigkeit"
        assert gettext("Water pressure") == "Wasserdruck"
        assert gettext("Signal strength") == "Signalstärke"
        assert gettext("Zero pressure offset") == "Nullabgleich"
