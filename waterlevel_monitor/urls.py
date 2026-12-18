#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from django.urls import path

from . import views

urlpatterns = [
    path("", views.index, name="index"),
    path("tanks/", views.manage, name="manage"),
    path("tanks/new/", views.create_tank, name="create_tank"),
    path("tanks/<int:pk>/", views.detail, name="detail"),
    path("tanks/<int:pk>/settings/", views.update_config, name="update_config"),
    path("tanks/<int:pk>/device/", views.write_device, name="write_device"),
    path("tanks/<int:pk>/device/zero-offset/", views.zero_offset, name="zero_offset"),
    path("tanks/<int:pk>/assign/", views.assign_tank, name="assign"),
    path("tanks/<int:pk>/delete/", views.delete_tank, name="delete"),
    path("devices/<int:endpoint_pk>/adopt/", views.adopt, name="adopt"),
]
