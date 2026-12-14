// Tables the firmware needs to convert a HOMEd library file itself (external converters, library/zb_homed.c).
// zb_homed_tab.c is generated: python3 tools/dbgen.py --c-tables library/zb_homed_tab.c (HOMEd sources + expose.json).
#pragma once
#include <stdint.h>

typedef struct { const char *name; uint16_t c; } zb_homed_bind_t;                                       // BindingObject
typedef struct { const char *name; uint16_t c, a; } zb_homed_poll_t;                                    // PollObject (poll.h)
typedef struct { const char *name; uint16_t c, a; uint8_t t; uint16_t min, max; int32_t ch; } zb_homed_rep_t; // ReportingObject, one per attribute
typedef struct { const char *name; const char *meta; } zb_homed_expose_t;                              // expose.json type/unit/class/... as JSON

extern const zb_homed_bind_t zb_homed_bind[];
extern const unsigned zb_homed_bind_n;
extern const zb_homed_rep_t zb_homed_rep[];
extern const unsigned zb_homed_rep_n;
extern const zb_homed_poll_t zb_homed_poll[];
extern const unsigned zb_homed_poll_n;
extern const zb_homed_expose_t zb_homed_expose[]; // sorted by name
extern const unsigned zb_homed_expose_n;
