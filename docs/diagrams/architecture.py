"""Architecture diagram, drawn with open-diagram (https://github.com/lukendeasy/open-diagram).
Regenerate: pip install open-diagram (Python >= 3.10); python3 docs/diagrams/architecture.py
Writes architecture.svg next to this script (no browser needed)."""
import os
from open_diagram import Diagram, Panel, Tiles, Theme

# Phone-friendly: narrow vertical layout, large text, opaque white background.
T = Theme(title=24, subtitle=16, panel_title=19, panel_sub=15, tile=17, tile_sub=15, body=15, small=15, legend=15, min_text=14)
def P(title, items, sub=None):
    return Panel(title, Tiles(items, cols=1), sub=sub)
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "architecture")

d = Diagram("xzg_zigbee_coordinator", subtitle="Everything above adapter/ runs in the zb_core task", theme=T, legend=False, routing="orthogonal")
(app,), (api, mqtt), (hz, lib), (core,), (ad,), (tr,), (radio,) = d.rows([
    [P("Your application", ["Network, HTTP, MQTT", "Settings"], sub="xzg_zigbee_start(cfg)")],
    [P("api/", ["REST"]), P("mqtt/", ["State, set / cmd", "HA + HOMEd discovery"])],
    [P("handlers/ + zcl/", ["Properties", "Actions"]), P("library/", ["Device library"])],
    [P("src/ + core/", ["Device DB, interview", "ZDO, groups, network"], sub="zb_core task")],
    [P("adapter/", ["Z-Stack MT", "EZSP + ASH", "ZBOSS"])],
    [P("transport/", ["UART", "TCP"])],
    [P("Radio", ["CC26x2 / CC1352", "EFR32", "ESP32-H2 / C6"])],
], col_gap=36, gap=52)
d.link(app, api); d.link(app, mqtt)
d.link(api, hz); d.link(mqtt, lib)
d.link(hz, core); d.link(lib, core)
d.link(core, ad); d.link(ad, tr); d.link(tr, radio)
d.save(OUT, png=False)
