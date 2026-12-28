// Copyright (c) 2026 OldGuyDevelopment
//
// Zigbee2MQTT external converter for OG Bridge (Zigbee router with WiFi tunnel)
//
// Optional: Zigbee2MQTT shows all values without it.  This file adds the
// device picture, German names and plain property names.
// Installation: see "Zigbee2MQTT and ZHA" in README.md
//
// Endpoints and clusters must match main/bridge_status.c.

import {access as ea, presets as e} from 'zigbee-herdsman-converters/lib/exposes';

// Device picture: case/ogbridge-logo.svg on white, 256 x 256 PNG
const ICON = 'data:image/png;base64,' +
    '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';

const round = (digits) => (v) => Number(v.toFixed(digits));

const VALUES = [
    {ep: 1, cluster: 'genBinaryInput', from: (v) => (v ? 'aktiv' : 'inaktiv'),
        expose: e.enum('tunnel', ea.STATE_GET, ['aktiv', 'inaktiv']).withLabel('Tunnel')
            .withDescription('Verbindung zur anderen Bridge')},
    {ep: 2, cluster: 'genBinaryInput', from: Boolean,
        expose: e.binary('tunnel_problem', ea.STATE_GET, true, false).withLabel('Tunnel gestört')
            .withDescription('Tunnel weg, oder in der letzten Minute gingen Pakete verloren')
            .withHomeAssistant({deviceClass: 'problem'})},
    {ep: 4, cluster: 'genAnalogInput', from: round(0),
        expose: e.numeric('missed_messages', ea.STATE_GET).withLabel('Verpasste Gerätemeldungen')
            .withDescription('Meldungen von Geräten, die diese Bridge nicht weitergeben konnte, seit dem letzten Start')
            .withHomeAssistant({icon: 'mdi:message-alert'})},
    {ep: 1, cluster: 'genAnalogInput', from: round(0),
        expose: e.numeric('wifi_signal', ea.STATE_GET).withLabel('WLAN-Signal').withUnit('dBm')
            .withDescription('Empfang am Standort, gut ab etwa -65 dBm')
            .withCategory('diagnostic').withHomeAssistant({deviceClass: 'signal_strength'})},
    {ep: 3, cluster: 'genAnalogInput', from: round(0),
        expose: e.numeric('lost_packets', ea.STATE_GET).withLabel('Verlorene Pakete')
            .withDescription('Im Tunnel verlorene Pakete seit dem letzten Start')
            .withCategory('diagnostic').withHomeAssistant({icon: 'mdi:package-variant-remove'})},
    {ep: 2, cluster: 'genAnalogInput', from: round(0),
        expose: e.numeric('tunnel_delay', ea.STATE_GET).withLabel('Tunnel-Verzögerung').withUnit('ms')
            .withDescription('Mittlere Zeit, bis die andere Bridge ein Paket bestätigt')
            .withCategory('diagnostic').withHomeAssistant({icon: 'mdi:timer-outline'})},
    {ep: 5, cluster: 'genAnalogInput', from: round(1),
        expose: e.numeric('uptime', ea.STATE_GET).withLabel('Laufzeit').withUnit('h')
            .withDescription('Zeit seit dem letzten Start')
            .withCategory('diagnostic').withHomeAssistant({icon: 'mdi:clock-outline'})},
    {ep: 1, cluster: 'genBasic', attr: 'locationDesc', from: String,
        expose: e.text('ip_address', ea.STATE_GET).withLabel('IP-Adresse')
            .withDescription('Adresse im Heimnetz, dort öffnet sich die Seite der Bridge')
            .withCategory('diagnostic').withHomeAssistant({icon: 'mdi:ip-network'})},
];

// The bridge reports on its own: nothing to bind or to configure.
const fromZigbee = ['genBinaryInput', 'genAnalogInput', 'genBasic'].map((cluster) => ({
    cluster,
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg) => {
        const value = VALUES.find((v) => v.cluster === cluster && v.ep === msg.endpoint.ID);
        const raw = value && msg.data[value.attr ?? 'presentValue'];
        if (raw === undefined) return;
        return {[value.expose.property]: value.from(raw)};
    },
}));

const toZigbee = [{
    key: VALUES.map((v) => v.expose.property),
    convertGet: async (entity, key, meta) => {
        const value = VALUES.find((v) => v.expose.property === key);
        await meta.device.getEndpoint(value.ep).read(value.cluster, [value.attr ?? 'presentValue']);
    },
}];

export default {
    zigbeeModel: ['ogbridge-01'],
    model:       'ogbridge-01',
    vendor:      'OldGuyDev',
    description: 'Zigbee router with WiFi tunnel',
    icon:        ICON,
    fromZigbee,
    toZigbee,
    exposes:     VALUES.map((v) => v.expose),
};
