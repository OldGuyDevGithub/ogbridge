/**
 * rcp_src_match.c  –  waiting-data table of the external radio (ESP32-H2)
 *
 * The radio must tell a polling child within microseconds whether data is
 * waiting, so the Zigbee core keeps a table of such children in the radio.
 * With the external radio two things are missing in esp-zigbee-lib 2.1.1 +
 * ESP-IDF 5.4:
 *   - removing a single entry: esp_radio_spinel_clear_short_entry() and
 *     .._extended_entry() are weak stubs returning ESP_ERR_NOT_SUPPORTED.
 *     Children stay listed for ever, are kept awake for nothing at each poll,
 *     and fill the table.
 *   - reporting a full table: the add request always succeeds, so further
 *     children would never fetch their data, e.g. the network key on a join.
 *
 * We keep a copy here.  Removing = clear the table and add the others again.
 * Called with the Zigbee lock held.  Link options --wrap, see CMakeLists.txt.
 */

#include "sdkconfig.h"

#if CONFIG_ZB_RADIO_SPINEL_UART

#include "ezbee/platform/radio.h"
#include <string.h>

#define TABLE_SIZE  20      /* CONFIG_IEEE802154_PENDING_TABLE_SIZE of the H2 */

typedef struct {
    uint8_t addr[TABLE_SIZE][8];
    int     count;
} table_t;

static table_t s_table[2];  /* [0] extended, [1] short addresses */

ezb_err_t __real_ezb_plat_radio_add_src_match_entry(const uint8_t *addr, bool is_short);
ezb_err_t __wrap_ezb_plat_radio_add_src_match_entry(const uint8_t *addr, bool is_short);
ezb_err_t __wrap_ezb_plat_radio_clear_src_match_entry(const uint8_t *addr, bool is_short);
void __real_ezb_plat_radio_clear_src_match_entries(bool is_short);
void __wrap_ezb_plat_radio_clear_src_match_entries(bool is_short);

static int find(const table_t *t, const uint8_t *addr, bool is_short)
{
    for (int i = 0; i < t->count; i++) {
        if (memcmp(t->addr[i], addr, is_short ? 2 : 8) == 0) return i;
    }
    return -1;
}

ezb_err_t __wrap_ezb_plat_radio_add_src_match_entry(const uint8_t *addr, bool is_short)
{
    table_t *t = &s_table[is_short];
    if (find(t, addr, is_short) >= 0) return EZB_ERR_NONE;
    if (t->count == TABLE_SIZE) return EZB_ERR_NO_MEM;   /* core then announces data to all */

    ezb_err_t err = __real_ezb_plat_radio_add_src_match_entry(addr, is_short);
    if (err == EZB_ERR_NONE) memcpy(t->addr[t->count++], addr, is_short ? 2 : 8);
    return err;
}

ezb_err_t __wrap_ezb_plat_radio_clear_src_match_entry(const uint8_t *addr, bool is_short)
{
    table_t *t = &s_table[is_short];
    int      i = find(t, addr, is_short);
    if (i < 0) return EZB_ERR_NOT_FOUND;

    memmove(t->addr[i], t->addr[--t->count], sizeof(t->addr[0]));
    __real_ezb_plat_radio_clear_src_match_entries(is_short);
    for (i = 0; i < t->count; i++) {
        __real_ezb_plat_radio_add_src_match_entry(t->addr[i], is_short);
    }
    return EZB_ERR_NONE;
}

void __wrap_ezb_plat_radio_clear_src_match_entries(bool is_short)
{
    s_table[is_short].count = 0;
    __real_ezb_plat_radio_clear_src_match_entries(is_short);
}

#endif /* CONFIG_ZB_RADIO_SPINEL_UART */
