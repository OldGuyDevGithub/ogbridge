# Copyright (c) 2026 OldGuyDevelopment
"""OG Bridge: tells ZHA what the values of the bridge are, for fitting icons and texts.

ZHA creates all entities by itself, but only knows their names and numbers.  See the README,
section "Zigbee2MQTT and ZHA".  The endpoints are those in main/bridge_status.c.
"""

from zha.application.platforms.sensor import AnalogInputSensor
from zhaquirks.builder import (
    SIGNAL_STRENGTH_DECIBELS_MILLIWATT,
    BinarySensorDeviceClass,
    QuirkBuilder,
    SensorDeviceClass,
)
from zigpy.zcl.clusters.general import AnalogInput, Basic, BinaryInput


class WifiSignal(AnalogInputSensor):
    """Zigbee has no unit for dBm, so the bridge cannot report it."""

    def recompute_capabilities(self) -> None:
        """Set name, class and unit after ZHA read what the bridge says."""
        super().recompute_capabilities()
        self._attr_fallback_name = "WiFi signal"
        self._attr_device_class = SensorDeviceClass.SIGNAL_STRENGTH
        self._attr_native_unit_of_measurement = SIGNAL_STRENGTH_DECIBELS_MILLIWATT


class IpAddress(AnalogInputSensor):
    """The whole address instead of its last number.  The bridge sends both, the text first."""

    # Home Assistant expects a number as soon as one of these is set
    _attr_state_class = None

    def recompute_capabilities(self) -> None:
        """Set the name after ZHA read what the bridge says."""
        super().recompute_capabilities()
        self._attr_fallback_name = "IP address"
        self._attr_native_unit_of_measurement = None
        self._attr_suggested_display_precision = None

    @property
    def native_value(self) -> str | None:
        """Return the text, unknown until the bridge sent it."""
        basic = self._cluster.endpoint.device.endpoints[1].in_clusters[Basic.cluster_id]
        text = basic.get(Basic.AttributeDefs.location_desc.name)
        return str(text) if text else None


(
    QuirkBuilder("OldGuyDev", "ogbridge-01")
    # Tunnel: connected / disconnected
    .change_entity_metadata(
        endpoint_id=1,
        cluster_id=BinaryInput.cluster_id,
        new_device_class=BinarySensorDeviceClass.CONNECTIVITY,
    )
    # Tunnel problem: OK / problem
    .change_entity_metadata(
        endpoint_id=2,
        cluster_id=BinaryInput.cluster_id,
        new_device_class=BinarySensorDeviceClass.PROBLEM,
    )
    .replaces_entity(
        AnalogInputSensor,
        WifiSignal,
        endpoint_id=1,
        cluster_id=AnalogInput.cluster_id,
    )
    # Tunnel delay in ms
    .change_entity_metadata(
        endpoint_id=2,
        cluster_id=AnalogInput.cluster_id,
        new_device_class=SensorDeviceClass.DURATION,
    )
    # Uptime in hours
    .change_entity_metadata(
        endpoint_id=5,
        cluster_id=AnalogInput.cluster_id,
        new_device_class=SensorDeviceClass.DURATION,
    )
    .replaces_entity(
        AnalogInputSensor,
        IpAddress,
        endpoint_id=6,
        cluster_id=AnalogInput.cluster_id,
    )
    .add_to_registry()
)
