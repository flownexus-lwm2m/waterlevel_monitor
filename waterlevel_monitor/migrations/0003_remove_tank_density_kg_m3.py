#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from django.db import migrations


class Migration(migrations.Migration):
    dependencies = [
        ("waterlevel_monitor", "0002_tank"),
    ]

    operations = [
        migrations.RemoveField(model_name="tank", name="density_kg_m3"),
    ]
