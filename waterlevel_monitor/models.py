#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from django.core.exceptions import ValidationError
from django.core.validators import MaxValueValidator, MinValueValidator
from django.db import models
from django.utils.translation import gettext_lazy as _


class Tank(models.Model):
    """A tank of a site with its geometry, and the endpoint that measures it.

    The endpoint is optional: a tank can exist before its device connects, and
    keeps its settings when the device changes.
    """

    site = models.ForeignKey(
        "sensordata.Site", on_delete=models.CASCADE, related_name="waterlevel_tanks"
    )
    endpoint = models.OneToOneField(
        "sensordata.Endpoint",
        on_delete=models.SET_NULL,
        null=True,
        blank=True,
        related_name="waterlevel_tank",
        verbose_name=_("Device"),
    )
    name = models.CharField(_("Name"), max_length=100)
    height_m = models.FloatField(
        _("Height (m)"),
        default=2.0,
        validators=[MinValueValidator(0.1), MaxValueValidator(100.0)],
        help_text=_("Water depth at which the tank is full."),
    )
    capacity_l = models.FloatField(
        _("Capacity (l)"),
        default=5000.0,
        validators=[MinValueValidator(1.0)],
        help_text=_("Volume of the full tank; the app assumes vertical walls."),
    )
    sensor_offset_m = models.FloatField(
        _("Sensor height (m)"),
        default=0.0,
        validators=[MinValueValidator(0.0), MaxValueValidator(10.0)],
        help_text=_("Height of the submerged sensor above the tank bottom."),
    )
    low_threshold_percent = models.FloatField(
        _("Low level (%)"),
        default=20.0,
        validators=[MinValueValidator(0.0), MaxValueValidator(100.0)],
        help_text=_("The tank drawing marks this level and turns red below it."),
    )
    updated_at = models.DateTimeField(auto_now=True)

    class Meta:
        ordering = ["name", "pk"]
        verbose_name = _("tank")

    def __str__(self):
        return self.name

    def clean(self):
        super().clean()
        # At or above the full depth, the level clamps to 100 % even in an empty tank.
        if (
            self.sensor_offset_m is not None
            and self.height_m is not None
            and self.sensor_offset_m >= self.height_m
        ):
            raise ValidationError(
                {"sensor_offset_m": _("The sensor height must be below the tank height.")}
            )
