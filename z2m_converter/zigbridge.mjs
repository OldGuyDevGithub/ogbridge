// Copyright (c) 2026 OldGuyDevelopment
//
// Zigbee2MQTT external converter for zigbridge (Zigbee router with WiFi tunnel)
//
// Installation: see "Zigbee2MQTT integration" in README.md
//
// The cluster must match main/bridge_status.c.

import * as m from 'zigbee-herdsman-converters/lib/modernExtend';

const CLUSTER = 'zigbridgeStatus';

// ZCL data types
const BOOL = 0x10, UINT16 = 0x21, UINT32 = 0x23, INT8 = 0x28;

// The bridge reports on its own: no reporting setup, values can only be read.
const common = {cluster: CLUSTER, access: 'STATE_GET', reporting: false};

// Device picture: case/zigbridge-logo.svg on white, 256 x 256 PNG
const ICON = 'data:image/png;base64,' +
    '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';

export default {
    zigbeeModel: ['zigbridge-01'],
    model:       'zigbridge-01',
    vendor:      'OldGuyDev',
    description: 'Zigbee router with WiFi tunnel',
    icon:        ICON,
    extend: [
        m.deviceAddCustomCluster(CLUSTER, {
            name: CLUSTER,
            ID: 0xfc5a,
            attributes: {
                tunnel:         {name: 'tunnel',         ID: 0, type: BOOL},
                tunnelProblem:  {name: 'tunnelProblem',  ID: 1, type: BOOL},
                missedMessages: {name: 'missedMessages', ID: 2, type: UINT32},
                wifiSignal:     {name: 'wifiSignal',     ID: 3, type: INT8},
                lostPackets:    {name: 'lostPackets',    ID: 4, type: UINT32},
                tunnelDelay:    {name: 'tunnelDelay',    ID: 5, type: UINT16},
                uptime:         {name: 'uptime',         ID: 6, type: UINT32},
            },
            commands: {},
            commandsResponse: {},
        }),
        m.enumLookup({
            ...common,
            name: 'tunnel',
            label: 'Tunnel',
            lookup: {aktiv: 1, inaktiv: 0},
            attribute: 'tunnel',
            description: 'Verbindung zur anderen Bridge',
        }),
        m.binary({
            ...common,
            name: 'tunnel_problem',
            label: 'Tunnel gestört',
            valueOn: [true, 1],
            valueOff: [false, 0],
            attribute: 'tunnelProblem',
            description: 'Tunnel weg, oder in der letzten Minute gingen Pakete verloren',
            homeassistant: {deviceClass: 'problem'},
        }),
        m.numeric({
            ...common,
            name: 'missed_messages',
            label: 'Verpasste Gerätemeldungen',
            attribute: 'missedMessages',
            description: 'Meldungen von Geräten, die diese Bridge nicht weitergeben konnte, seit dem letzten Start',
            homeassistant: {icon: 'mdi:message-alert'},
        }),
        m.numeric({
            ...common,
            name: 'wifi_signal',
            label: 'WLAN-Signal',
            unit: 'dBm',
            attribute: 'wifiSignal',
            description: 'Empfang am Standort, gut ab etwa -65 dBm',
            entityCategory: 'diagnostic',
            homeassistant: {deviceClass: 'signal_strength'},
        }),
        m.numeric({
            ...common,
            name: 'lost_packets',
            label: 'Verlorene Pakete',
            attribute: 'lostPackets',
            description: 'Im Tunnel verlorene Pakete seit dem letzten Start',
            entityCategory: 'diagnostic',
            homeassistant: {icon: 'mdi:package-variant-remove'},
        }),
        m.numeric({
            ...common,
            name: 'tunnel_delay',
            label: 'Tunnel-Verzögerung',
            unit: 'ms',
            attribute: 'tunnelDelay',
            description: 'Mittlere Zeit, bis die andere Bridge ein Paket bestätigt',
            entityCategory: 'diagnostic',
            homeassistant: {icon: 'mdi:timer-outline'},
        }),
        m.numeric({
            ...common,
            name: 'uptime',
            label: 'Laufzeit',
            unit: 'h',
            scale: 60,
            precision: 1,
            attribute: 'uptime',
            description: 'Zeit seit dem letzten Start',
            entityCategory: 'diagnostic',
            homeassistant: {icon: 'mdi:clock-outline'},
        }),
    ],
};
