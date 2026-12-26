# Virtual link: how OG Bridge extends a Zigbee network over WiFi

## Idea

Two OG Bridge boards join the **same** Zigbee network as ordinary routers.
Each board's Zigbee stack is made to believe that the other board is a
**direct radio neighbour**. The MAC frames between the two boards travel
over UDP/WiFi instead of over the air.

Because both stacks see a normal neighbour, everything above the MAC layer
works unchanged and is handled by the Zigbee stack itself: routing, route
discovery, link status, NWK/APS security, retries and end-device parenting.
OG Bridge only moves MAC frames. It does not interpret Zigbee traffic.

```
 Zigbee devices ~~air~~ [OG Bridge B] ==UDP/WiFi== [OG Bridge A] ~~air~~ coordinator (Z2M)
                         router                     router
                         ^ peer is a 1-hop neighbour of A, and vice versa
```

## Why this needs esp-zigbee-lib 2.x

esp-zigbee-lib 1.x was built on ZBOSS. There, the stack drives the 802.15.4
driver directly, and an application cannot add a neighbour or a link (see the
git history of `NWK_INJECTION_PROBLEM.txt`).

Since 2.0.0, Espressif ships its own stack. It talks to the radio only through
a documented platform API (`include/ezbee/platform/radio.h`):

| Direction | Function | Implemented in |
|---|---|---|
| stack → radio | `ezb_plat_radio_transmit()` | `libesp-zigbee-idf.*.a` (port) |
| radio → stack | `ezb_plat_radio_transmit_done()` | `libesp-zigbee-core.*.a` (stack) |
| radio → stack | `ezb_plat_radio_receive_done()` | `libesp-zigbee-core.*.a` (stack) |

The core library references `ezb_plat_radio_transmit` as an undefined
symbol, so the link option `-Wl,--wrap=ezb_plat_radio_transmit` (see
`main/CMakeLists.txt`) routes every transmission through
`__wrap_ezb_plat_radio_transmit()` in `main/zb_vlink.c`.

The radio itself is a second chip, an ESP32-H2 or another C6, connected by UART (see
[radio/](radio/README.md)). The wrapped functions are the same ones as
with a radio inside the chip, so the virtual link does not depend on it.

## Frame handling (`main/zb_vlink.c`)

| Outgoing MAC frame | Action |
|---|---|
| Data frame, destination = peer (short or IEEE address) | UDP only. The stack gets "transmitted", with a locally generated ACK when one was requested. |
| Data frame, destination = 0xFFFF (broadcast) | Over the air **and** over UDP. |
| Everything else (beacons, MAC commands, other unicast) | Over the air, unchanged. |

An incoming UDP frame first passes the same PAN and address filter the radio
hardware would apply. It is then handed to the stack with
`ezb_plat_radio_receive_done()` (RSSI −40 dBm, LQI 255, so the stack assigns
the tunnel link cost 1).

When the link goes down (nothing heard from the peer for 30 s),
every frame goes over the air again. Unicasts to the peer then fail with
NO_ACK, and the stack repairs its routes as it would for any lost neighbour.

### Execution context

The following was verified by disassembling `libesp-zigbee-idf.native.a` and
`libesp-zigbee.a` 2.1.1:

- The Zigbee main loop holds the recursive Zigbee lock while it runs the
  platform processing. The stack calls `ezb_plat_radio_transmit()` from there,
  and the port delivers `transmit_done` and `receive_done` from there too
  (802.15.4 ISRs only signal an eventfd).
- zb_vlink therefore calls `transmit_done` and `receive_done` from its own
  tasks with `esp_zigbee_lock_acquire()` held. It then wakes the main loop
  with `ezb_tasklet_signal_pending()`.
- The port releases the driver RX buffer immediately after `receive_done`,
  so the stack must process received frames synchronously. A stack-local
  buffer is therefore enough.
- `ezb_radio_frame_t.length` is the PHR value and includes the 2-byte FCS.
- Every request to the radio chip (e.g. "data is waiting for this child") runs in the
  calling task and takes about 4.5 KB of stack. This applies to all tasks that
  call the stack, including `udp_rx` and `vlink_tx`.

## UDP protocol (`main/udp_comm.c`, port 12345)

```
0  "ZL"   magic
2  0x01   protocol version
3  type   1 = FRAME, 2 = HELLO, 3 = FRAME_SEQ, 4 = ACK
FRAME:     [len][PSDU without FCS]                     old firmware only
HELLO:     [short:2][ieee:8][pan:2][channel:1][joined:1][features:1]   every 3 s
FRAME_SEQ: [session:4][seq:2][len][PSDU without FCS]
ACK:       [session:4][seq:2]
```

Bits of `features`: 0 = confirms frames, 1 = lost a frame in the last minute.
The second one lets the bridge near the coordinator report trouble that only
the remote one notices.

Only datagrams from the configured peer IP are accepted.

### Confirmed delivery

- The peer confirms every FRAME_SEQ. Without confirmation the frame is
  repeated after 50 ms, then at growing intervals up to 400 ms, for at most
  10 s. This covers short WiFi outages. Broadcasts are confirmed too, because
  route discovery and link status depend on them.
- **Only one frame is under way at a time.** The order must not change: every
  frame between the boards carries an increasing NWK frame counter, and the
  stack drops an overtaken frame as a replay.
- The stack gets "transmitted" as soon as the frame is in the queue. It can
  send only one frame at a time. If it had to wait for the peer, it would miss
  the polls of its sleepy children.
- A peer with old firmware (no features byte) gets plain FRAMEs, sent once.

### Keeping the neighbour

The stack ages a router by one every 15 s without its link status broadcast.
At age 3 it sets the outgoing cost to 0 and deletes all routes through this
neighbour (`nwk_neighbor_table_handle_link_status_period`, lib 2.1.1). After
an outage both sides then need up to a minute to know each other again, and
messages of the remote devices got lost meanwhile. So every HELLO checks the
entry of the peer and, if needed, restores it with
`ezb_nwk_set_neighbor_info()`.

### Testing

`POST /link?loss=<percent>&secs=<n>` drops packets on purpose in both
directions. `GET /ping` sends a node descriptor request to the coordinator and
reports the time until the answer. `GET /link` shows repeated and lost frames
and the state of neighbour and route.

## Commissioning

The remote board usually has no Zigbee neighbour in radio range, so it cannot
join over the air at its final location. Router rejoin on reboot is disabled
(`ezb_bdb_set_router_rejoin_required(false)`). As a result, the procedure is:

1. Flash both boards and configure WiFi and the peer IP.
2. Place **both** near the coordinator. Open permit-join in Z2M. Hold each
   button for 5 s until it has joined.
3. Move the remote board to its location. After a reboot it resumes the
   stored network, and it reaches the mesh through the virtual link once the
   HELLOs are exchanged (web UI: `Link: UP, peer 0x....`).
4. Pair remote Zigbee devices: open permit-join (Z2M, or hold the remote
   board's button for 5 s) and pair them next to the remote board.

## Open points / to verify on hardware

- Outages longer than 10 s still lose frames. The stack does not learn about
  it; devices that expect an answer repeat their message themselves.
- No authentication beyond the source-IP check. Add an HMAC before using
  this on an untrusted LAN.
- v1 → v2 NVRAM migration is not implemented, so boards flashed with v1
  firmware must join again.
