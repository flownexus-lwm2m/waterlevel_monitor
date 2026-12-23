#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from importlib.metadata import version

from django.utils.translation import gettext_lazy as _
from fleet.metrics import BELOW, DISTRIBUTION, Metric
from ui.customer_apps import CustomerAppConfig


def _fill_levels(endpoints):
    from .tanks import fill_levels

    return fill_levels(endpoints)


class WaterlevelMonitorConfig(CustomerAppConfig):
    name = "waterlevel_monitor"
    verbose_name = _("Waterlevel Monitor")
    slug = "waterlevel"
    version = version("waterlevel-monitor")
    default = True
    default_auto_field = "django.db.models.BigAutoField"
    theme_css = "waterlevel_monitor/theme.css"
    logo = "waterlevel_monitor/logo.svg"
    fleet_metrics = (
        Metric(
            "waterlevel_fill",
            _("Tank fill level"),
            _fill_levels,
            DISTRIBUTION,
            unit="%",
            buckets=(20, 40, 60, 80, 100),
            threshold=(BELOW, 20),
        ),
    )
