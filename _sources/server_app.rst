.. SPDX-License-Identifier: Apache-2.0
   Copyright (c) 2026 Jonas Remmert

.. _server-app:

Server App
==========

.. meta::
   :description: Django customer app of the Waterlevel Monitor: level
      calculation, tank configuration, pages, permissions and fleet metric.

The Django app ``waterlevel_monitor`` registers as a flownexus customer app
with the slug ``waterlevel``, so its pages are at ``/apps/waterlevel/``. The
``flownexus.apps`` entry point in ``pyproject.toml`` adds it to
``INSTALLED_APPS``.

Level Calculation
-----------------

``calculations.py`` calculates the level from the water pressure
(``3323/0/5700``) and the air pressure (``3323/1/5700``), both in kPa:

.. code-block:: text

   depth = min(max(0, (p_water - p_air) × 1000 / (ρ × g)) + sensor_offset, height)

- **ρ:** 1000 kg/m³, the density of water.
- **g:** 9.80665 m/s².
- **sensor_offset:** ``sensor_offset_m``, the sensor height above the tank
  bottom.
- **height:** ``height_m``, the depth at which the tank is full.

From the depth, the app calculates:

- **Fill level:** 100 × depth / height, in percent.
- **Volume:** capacity × fill level / 100. The app assumes vertical walls.

If a device does not report ``3323/1``, the app uses 101.325 kPa and marks the
air pressure as estimated. The history chart uses, for each water sample, the
last air sample at or before it. Before the first air sample, it uses the
first air sample of the period.

The app calculates all values at request time and stores no level. A change
of the tank configuration thus applies to all stored values, also in the
history.

Tanks and Devices
-----------------

The ``Tank`` model stores one row per tank. A tank belongs to one site and
has an optional endpoint, the device that measures it:

- **Assignment:** An endpoint belongs to at most one tank. Assigning it to
  another tank removes it from the first tank, so a hardware swap keeps the
  tank and its settings. The history chart shows the values of the endpoint
  that is assigned now.
- **No device:** A tank without an endpoint shows no values. Operators can
  create a tank before its device connects.
- **Site change:** A tank shows the values of its endpoint only while the
  endpoint is in the site of the tank. If flownexus moves the endpoint to
  another site, the tank shows no device. Deleting the endpoint removes the
  assignment.
- **Deletion:** Deleting a tank keeps the stored values of its endpoint.

Migration ``0002_tank`` replaces the earlier ``TankConfig`` model: each row
becomes a tank in the site of its endpoint, with the endpoint name as default
name. Rows of endpoints without a site are dropped.

.. list-table::
   :header-rows: 1
   :widths: 26 14 22 38

   * - Field
     - Default
     - Limits
     - Function
   * - ``site``
     - selected site
     - required
     - Site of the tank. Only members of the site see the tank.
   * - ``endpoint``
     - empty
     - endpoint of the site
     - Device that measures the tank.
   * - ``name``
     - endpoint name for an added device
     - 1 to 100 characters
     - Display name.
   * - ``height_m``
     - 2.0
     - 0.1 to 100 m
     - Water depth at which the tank is full.
   * - ``capacity_l``
     - 5000
     - 1 l or more
     - Volume of the full tank.
   * - ``sensor_offset_m``
     - 0.0
     - 0 to 10 m
     - Height of the submerged sensor above the tank bottom.
   * - ``low_threshold_percent``
     - 20
     - 0 to 100 %
     - Fill level that the tank gauge marks. Below it, the gauge is red.

Pages
-----

- **Tanks (``/apps/waterlevel/``):** One card per tank with a gauge, fill
  level, volume, water and air temperature, battery level (``3/0/9``),
  reachability and the fill level of the last 24 hours on a 0–100 % scale.
  The cards fill the page width, because a site has few tanks. A battery
  level of 20 % or less shows as low.
- **Manage tanks (``/apps/waterlevel/tanks/``):** Add a tank, assign or
  remove its device, and delete it. The device list shows the endpoints of
  the selected site, the ones that report ``3323/0/5700`` first. For
  Operators, the callout **Unassigned pressure devices** lists the endpoints
  of the site that report ``3323/0/5700`` and have no tank; **Add as tank**
  creates a tank for one of them.
- **Tank detail (``/apps/waterlevel/tanks/<pk>/``):** Tiles with the current
  values, history, tank settings form, and device configuration
  (``42769/0``). A tile selects the value that the history shows. The battery
  tile also shows the battery voltage (``3/0/7/0``) when the device reports it.
  If the water pressure is more than 300 Pa (approximately 3 cm of water) below
  the air pressure, a warning callout above the tiles explains that the depth
  is clamped to 0 m above the sensor. Smaller differences are in the sensor
  tolerance and show no warning.

The sidebar shows the version of the installed app package above the flownexus
version. The build reads it from the root ``VERSION`` file, which also sets the
firmware version. The firmware on a device can have a different version.

The history shows one value at a time: fill level (default), water
temperature, air temperature, water pressure, air pressure or battery level,
plus air humidity (``3304/0/5700``) and signal strength (``4/0/2``) when the
device reports them. It covers 6 hours, 24 hours (default), 7 days, 30 days,
1 year, or a custom range of date and time in the time zone of the user
profile. A link with dates only selects whole days. The period links, the
custom range form and the tiles replace the tank section with htmx, so the
page does not reload.

The chart uses the flownexus chart layer (``ui.charts``, ``{% chart %}``,
uPlot). It shows at most 800 points: for more values, the database
calculates the mean, minimum and maximum of equal time buckets (TimescaleDB
``time_bucket``), and the chart draws the minimum to maximum as a band. For
the fill level, the app calculates the level from the mean, minimum and
maximum water pressure. A gap of more than three times the usual interval
breaks the line. Fill level, air humidity and battery level use a fixed scale
from 0 to 100 %. Drag across the chart to select a custom range; **Zoom out**
shows a custom range three times as wide. **Latest** is the newest value in
the range. The tank cards show the fill level of the last 24 hours as a small
chart of the same type.

The device configuration form shows each writable resource of object 42769
with its last reported value. The form shows the sampling and report interval
in minutes and accepts 1 to 1440 whole minutes. The app converts them to
seconds, the unit of the LwM2M resources. A report interval below 10 minutes
shows a warning that the battery life is shorter. A write goes to the flownexus
operation queue, and the device gets it when it is online. When both water and
air pressure are reported, **Zero offset** calculates the pressure offset
(``current_offset + (p_air − p_water) × 1000`` Pa) and, after confirmation,
queues a write to ``42769/0/2``. This compensates the static tolerance between
the two pressure sensors; altitude and weather changes cancel out automatically
through the air pressure sensor. Zero the offset only while the water sensor is
out of the water (in air), otherwise the current water depth is zeroed as 0 m.
If flownexus does not know object 42769, the form shows a hint to mount
``lwm2m-models/`` and set ``FLOWNEXUS_LWM2M_MODELS_DIR``.

Permissions
-----------

The app uses the flownexus site roles (see `Access Control
<https://docs.flownexus.org/devices/access_control.html>`_):

- **Viewer:** Reads the tank list and the tank detail.
- **Operator:** Also adds, assigns and deletes tanks, saves tank settings
  and writes to object 42769.
- **All sites:** All pages are read-only, also for an Operator. Each tank card
  shows the site name.

All views require site membership. Members with the access **Apps only** see
only the customer apps of their site.

Live Updates
------------

The tank list and the tank detail subscribe to the flownexus ``/events/``
stream for the ``data`` and ``endpoints`` topics of the selected site, or of
all available sites (up to 64 topics). On an event, htmx loads the page again
and replaces only the live part. The forms do not reload. See `Live Updates
<https://docs.flownexus.org/developer/architecture.html#dev-live-updates>`_.

Fleet Metric
------------

``WaterlevelMonitorConfig.fleet_metrics`` adds ``waterlevel_fill`` (**Tank
fill level**) to the flownexus Overview widget **Fleet metrics**. It shows
the median fill level across tanks with an assigned endpoint, the count
reporting, and how many tanks are below 20 %.

The app also sets ``theme_css`` (accent color) and ``logo``.

Translations
------------

The app has a German translation in
``waterlevel_monitor/locale/de/LC_MESSAGES/django.po``. Update and compile it,
then check that no string is untranslated or fuzzy:

.. code-block:: console

   host:~/workspace/waterlevel_monitor$ make translations
   host:~/workspace/waterlevel_monitor$ make check-translations

``make translations`` needs a flownexus checkout in ``FLOWNEXUS_DIR`` and the
GNU gettext tools.
