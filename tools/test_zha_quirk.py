# Copyright (c) 2026 OldGuyDevelopment
"""Loads zha_quirk/ the way Home Assistant does and lets the real ZHA build an OG Bridge from it.

  pip install zha==2.5.2 zha-quirks==2.5.1        (versions of Home Assistant 2026.12)
  python tools/test_zha_quirk.py
"""
import asyncio, sys
from pathlib import Path
from unittest.mock import AsyncMock

import zhaquirks
import zigpy.application, zigpy.types as t
from zha.application.gateway import Gateway
from zha.application.helpers import CoordinatorConfiguration, ZHAConfiguration, ZHAData
from zha.quirks import DEVICE_REGISTRY
from zigpy.zcl.clusters.general import AnalogInput, Basic, BinaryInput, Identify
from zigpy.zdo import types as zdo_t

ROOT = Path(__file__).resolve().parent.parent
# endpoint, cluster, description, unit, value, as in main/bridge_status.c
VALUES = [(1, BinaryInput, 'Tunnel', None, 0), (2, BinaryInput, 'Tunnel problem', None, 1), (4, AnalogInput, 'Missed messages', 95, 3.0), (1, AnalogInput, 'WiFi signal dBm', 95, -78.0),
          (3, AnalogInput, 'Lost packets', 95, 0.0), (2, AnalogInput, 'Tunnel delay', 159, 52.0), (5, AnalogInput, 'Uptime', 71, 1.5),
          (6, AnalogInput, 'IP address ends with', 95, 108.0)]
# name: class, unit, value
WANT = {'Tunnel': ('connectivity', None, False), 'Tunnel problem': ('problem', None, True), 'Missed messages': (None, None, 3.0), 'WiFi signal': ('signal_strength', 'dBm', -78.0),
        'Lost packets': (None, None, 0.0), 'Tunnel delay': ('duration', 'ms', 52.0), 'Uptime': ('duration', 'h', 1.5), 'IP address': (None, None, '192.168.1.108')}


def bridge(app):
    dev = app.add_device(ieee=t.EUI64.convert('40:4c:ca:ff:fe:00:00:01'), nwk=0x1234)
    dev.node_desc = zdo_t.NodeDescriptor(logical_type=zdo_t.LogicalType.Router, complex_descriptor_available=0, user_descriptor_available=0, reserved=0, aps_flags=0, frequency_band=8,
                                         mac_capability_flags=142, manufacturer_code=0x131B, maximum_buffer_size=108, maximum_incoming_transfer_size=1000, server_mask=0,
                                         maximum_outgoing_transfer_size=1000, descriptor_capability_field=0)
    for n in range(1, 7):
        ep = dev.add_endpoint(n); ep.profile_id = 260; ep.device_type = 8 if n == 1 else 12; ep.status = 1
    for c in (Basic, Identify): dev.endpoints[1].add_input_cluster(c.cluster_id)
    dev.manufacturer, dev.model = 'OldGuyDev', 'ogbridge-01'
    dev.endpoints[1].basic.update_attribute(Basic.AttributeDefs.location_desc.id, '192.168.1.108')
    for ep, c, name, unit, value in VALUES:
        cl = dev.endpoints[ep].add_input_cluster(c.cluster_id); cl.update_attribute(c.AttributeDefs.description.id, name); cl.update_attribute(c.AttributeDefs.present_value.id, value)
        if unit: cl.update_attribute(c.AttributeDefs.engineering_units.id, unit); cl.update_attribute(c.AttributeDefs.resolution.id, 1.0)
    return dev


async def build(quirk):
    """Entities as ZHA creates them: unique ID -> name, class, unit, value."""
    methods = {m: AsyncMock() for m in zigpy.application.ControllerApplication.__abstractmethods__}
    app = type('App', (zigpy.application.ControllerApplication,), methods)({'device': {'path': 'none'}})
    gw = Gateway(ZHAData(config=ZHAConfiguration(coordinator_configuration=CoordinatorConfiguration(path='none', radio_type='ezsp')))); gw.application_controller = app
    dev = bridge(app)
    if quirk: dev = DEVICE_REGISTRY.resolve(dev)
    zha = gw.get_or_create_device(dev); await zha.async_initialize(from_cache=True)
    out = {}
    for (platform, uid), e in zha.platform_entities.items():
        if platform.value not in ('sensor', 'binary_sensor') or not any(c in uid for c in ('-12', '-15')): continue
        s = e.state; c = s.device_class
        if isinstance(s.native_value if platform.value == 'sensor' else None, str): assert (s.state_class, s.suggested_display_precision) == (None, None), 'Home Assistant would expect a number'
        out[uid] = (s.fallback_name, getattr(c, 'value', c), getattr(s, 'unit', None), s.is_on if platform.value == 'binary_sensor' else s.native_value)
    await zha.on_remove()
    return out


async def main():
    before = await build(False)
    zhaquirks.setup(str(ROOT / 'zha_quirk'))
    after = await build(True)
    bad = 0
    for uid, (name, *rest) in after.items():
        ok = WANT.get(name) == tuple(rest); bad += not ok
        print('ok ' if ok else 'BAD', f'{name:16}', *rest, '   before:', *before.get(uid, ('missing',)))
    if set(before) != set(after): bad += 1; print('BAD unique IDs changed, entities would appear twice', set(before) ^ set(after))
    if {v[0] for v in after.values()} != set(WANT): bad += 1; print('BAD values missing', set(WANT) - {v[0] for v in after.values()})
    print(bad, 'bad'); return bad

sys.exit(asyncio.run(main()) > 0)
