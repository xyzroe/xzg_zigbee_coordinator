#pragma once
// Internal helpers shared by handlers/*.c
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "zb_handlers.h"
#include "../zcl/zb_zcl.h"

typedef struct { const char *name; zb_prop_fn fn; uint16_t cluster; } zb_prop_entry_t;
// keys: '|' separated state keys served by the action (first = primary)
typedef struct { const char *name; zb_action_fn fn; uint16_t cluster; const char *keys; } zb_action_entry_t;

extern const zb_prop_entry_t zb_props_common[], zb_props_tuya[], zb_props_lumi[], zb_props_ptvo[], zb_props_other[];
extern const zb_action_entry_t zb_actions_common[], zb_actions_tuya[], zb_actions_lumi[], zb_actions_ptvo[], zb_actions_other[];

// Options: d->options[key], then the description's; "<key>_<ep>" of the endpoint being handled wins. A cJSON result may be a
// copy that lives until zb_handlers_rx() / zb_handlers_set() returns, or until zbh_opt_release(); do not keep it.
const cJSON *zbh_opt(const zb_device_t *d, const char *key);
const cJSON *zbh_opt_sub(const zb_device_t *d, const char *name, const char *key); // options[name][key]
double zbh_opt_num(const zb_device_t *d, const char *key, double def);
double zbh_opt_sub_num(const zb_device_t *d, const char *name, const char *key, double def);
bool zbh_opt_bool(const zb_device_t *d, const char *key);
int zbh_opt_type(const zb_device_t *d, const char *key);                         // cJSON type of the option, cJSON_Invalid = none
const cJSON *zbh_opt_child(const zb_device_t *d, const char *key, int i);        // options[key], member i (a large option is not copied as a whole)
void *zbh_opt_mark(void);                                                        // loops: free the copies of each round
void zbh_opt_release(void *mark);

// state writers (replace existing key)
void zbh_set_num(cJSON *st, const char *key, double v);  // rounded to 3 decimals
void zbh_set_str(cJSON *st, const char *key, const char *v);
void zbh_set_bool(cJSON *st, const char *key, bool v);

// Calls cb for each numeric attribute record of a report/read-rsp frame with matching id (0xFFFF = any)
typedef void (*zbh_num_cb)(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st);
int zbh_attrs(zb_device_t *d, const uint8_t *zcl, uint16_t len, uint16_t attr, zbh_num_cb cb, cJSON *st);

// TX helpers (cluster specific / write attribute); return 0 on success
int zbh_send_cmd(zb_device_t *d, uint8_t ep, uint16_t cluster, uint16_t manuf, uint8_t cmd, const uint8_t *pl, uint16_t plen);
int zbh_send_write(zb_device_t *d, uint8_t ep, uint16_t cluster, uint16_t manuf, uint16_t attr, uint8_t type, const void *val, uint16_t vlen);
int zbh_send_raw(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len);
uint8_t zbh_tsn(void);

// Tuya IR blaster: message the device fetches in chunks after the tuyaIRCode action (properties_tuya.c)
void zb_tuya_ir_message(const zb_device_t *d, const char *msg);

// value helpers for actions
int zbh_enum_index(const cJSON *v, const char *const *list); // string in list or number; -1
bool zbh_num(const cJSON *v, double *out);                  // number, numeric string, bool
double zbh_round(double v, int decimals);
const cJSON *zbh_enum_label(const zb_device_t *d, const char *name, int index); // option[name].enum[index] (list or map)
int zbh_enum_opt_index(const zb_device_t *d, const char *name, const cJSON *v);  // index of v in option[name].enum, -1
const cJSON *zbh_state(const zb_device_t *d, uint8_t ep, const char *key);       // d->state "<key>_<ep>", then "<key>"
void zbh_set_enum(const zb_device_t *d, cJSON *st, const char *key, const char *name, int index); // EnumProperty
int zbh_write_enum(zb_device_t *d, uint8_t ep, const char *name, uint16_t cluster, uint16_t manuf, uint16_t attr, uint8_t type,
                   const cJSON *v); // EnumAction
bool zbh_state_store(zb_device_t *d, uint8_t ep, const cJSON *v); // value of the current action key -> d->state

// color
void zbh_xy_to_rgb(double x, double y, uint8_t rgb[3]);
void zbh_rgb_to_xy(const uint8_t rgb[3], double *x, double *y);
void zbh_hs_to_rgb(double h /*0..360*/, double s /*0..1*/, uint8_t rgb[3]);
void zbh_rgb_to_hs(const uint8_t rgb[3], double *h, double *s);

// cluster specific command client -> server (remote buttons); f filled on true
bool zbh_cluster_cmd(const uint8_t *zcl, uint16_t len, zcl_frame_t *f);
// other properties of the frame's endpoint (description list) served by `cluster`, excluding `self` (homed multiple())
int zbh_cur_props_on(uint16_t cluster, const char *self);
uint32_t zbh_now(void); // ms, core tick time (last zb_handlers_reset_due)
// From a property: (re)arm the reset timer of state key `base` (ep suffix added like the parsed value) with an explicit
// timeout (homed property->setTimeout); ms 0 = cancel. On expiry the key gets `val` (static string) or the usual reset value.
void zbh_reset_set(const char *base, uint32_t ms, const char *val);
void zbh_reset_arm(const zb_device_t *d, const char *key, uint32_t ms); // from an action: full state key, usual reset value
uint32_t zbh_reset_ms(const zb_device_t *d, const char *base); // "<base>ResetTimeout" option of the current endpoint, ms
// thermostat programs, keys "<type>P<n>Hour|Minute|Temperature"
double zbh_prog_get(zb_device_t *d, uint8_t ep, const char *type, int n, const char *what, double def);
int zbh_prog_type(const char *key, const char *const *types); // index in types[] or -1
void zbh_prog_set(cJSON *st, const char *type, int n, uint16_t minutes, double temperature); // state keys of one transition
// homed PropertiesCustom / ActionsCustom: options customAttributes / customCommands (custom.c)
bool zbh_custom_any(const zb_device_t *d); // options of the current endpoint define any
void zbh_custom_rx(zb_device_t *d, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st);
const cJSON *zbh_custom_action(const zb_device_t *d, const char *key, bool *command); // entry with "action": true
int zbh_custom_set(zb_device_t *d, uint8_t ep, const char *key, const cJSON *o, bool command, const cJSON *v);
