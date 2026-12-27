// Spinel / CPC probes + EFR32 series from strings (owner: task-A). STUB: replace the bodies.
#include "zb_radio_fw.h"
#include "zb_radio_int.h"
#include <string.h>

bool zb_radio_spinel_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms)
{
    memset(out, 0, sizeof(*out));
    return false;
}

bool zb_radio_cpc_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms)
{
    memset(out, 0, sizeof(*out));
    return false;
}

bool zb_radio_fw_probe(const zb_radio_io_t *io, const int *bauds, zb_radio_fw_t *out)
{
    memset(out, 0, sizeof(*out));
    return false;
}

const char *zb_radio_efr32_series(const char *text) { return NULL; }

uint32_t zb_radio_efr32_flash_base(const char *series) { return UINT32_MAX; }
