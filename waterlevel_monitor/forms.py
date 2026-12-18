#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

from django import forms
from django.utils.translation import gettext_lazy as _

from .models import Tank


class EndpointChoiceField(forms.ModelChoiceField):
    def label_from_instance(self, obj):
        if getattr(obj, "reports_pressure", False):
            return _("%(endpoint)s (reports water pressure)") % {"endpoint": obj.endpoint}
        return obj.endpoint


class StyledForm:
    def style(self):
        for field in self.fields.values():
            css = "form-select" if isinstance(field.widget, forms.Select) else "form-control"
            field.widget.attrs["class"] = css


class TankConfigForm(StyledForm, forms.ModelForm):
    class Meta:
        model = Tank
        fields = [
            "name",
            "height_m",
            "capacity_l",
            "sensor_offset_m",
            "low_threshold_percent",
        ]

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.style()


class TankCreateForm(StyledForm, forms.Form):
    name = forms.CharField(label=_("Name"), max_length=100)
    endpoint = EndpointChoiceField(
        queryset=None, required=False, label=_("Device"), empty_label=_("No device yet")
    )

    def __init__(self, *args, endpoints, **kwargs):
        super().__init__(*args, **kwargs)
        self.fields["endpoint"].queryset = endpoints
        self.style()


class AssignForm(StyledForm, forms.Form):
    endpoint = EndpointChoiceField(
        queryset=None, required=False, label=_("Device"), empty_label=_("No device")
    )

    def __init__(self, *args, endpoints, **kwargs):
        super().__init__(*args, **kwargs)
        self.fields["endpoint"].queryset = endpoints
        self.style()


class DeviceWriteForm(forms.Form):
    resource = forms.TypedChoiceField(coerce=int, choices=[(0, "0"), (1, "1"), (2, "2")])
    value = forms.CharField(max_length=32)
