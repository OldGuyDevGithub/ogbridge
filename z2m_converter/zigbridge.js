// Zigbee2MQTT external converter for zigbridge (ESP32-C6 Zigbee-WiFi router)
//
// Installation:
//   1. Copy this file to the Zigbee2MQTT data folder on Home Assistant:
//      /config/zigbee2mqtt/zigbridge.js   (or wherever your z2m data dir is)
//   2. Add to /config/zigbee2mqtt/configuration.yaml:
//        external_converters:
//          - zigbridge.js
//   3. Restart Zigbee2MQTT

const definition = {
    zigbeeModel: ['zigbridge-01'],
    model:       'zigbridge-01',
    vendor:      'OldGuyDev',
    description: 'ESP32-C6 Zigbee-WiFi tunnel router',
    fromZigbee:  [],
    toZigbee:    [],
    exposes:     [],
};

module.exports = definition;