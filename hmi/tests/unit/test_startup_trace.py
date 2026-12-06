"""BSP/Graphics startup trace hook and its tie to the diagnostic ID catalog (#56, increment 3b)."""
import json
import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
FW = ROOT / "hmi" / "firmware"
BSP = FW / "components" / "bsp" / "display_touch"
GFX = FW / "components" / "graphics"
CATALOG = json.loads((FW / "architecture" / "diagnostic_ids.json").read_text(encoding="utf-8"))
HEADER = (BSP / "hmi_startup_trace.h").read_text(encoding="utf-8")
TRACE = {n: int(v, 16) for n, v in re.findall(r"HMI_TRACE_([A-Z0-9_]+)\s*=\s*(0x[0-9A-Fa-f]+)", HEADER)}


class Hook(unittest.TestCase):
    def test_install_emit_replace_remove(self):
        source = r"""
#include "hmi_startup_trace.h"
#include <stddef.h>
#include <assert.h>
static unsigned calls_a, calls_b; static uint32_t last; static int ctx_a, ctx_b;
static void sink_a(void *c, uint32_t id) { assert(c == &ctx_a); calls_a++; last = id; }
static void sink_b(void *c, uint32_t id) { assert(c == &ctx_b); calls_b++; last = id; }
int main(void) {
    hmi_startup_trace(HMI_TRACE_BSP_PANEL_INIT);                 /* no sink: harmless */
    hmi_startup_trace_install(sink_a, &ctx_a);
    hmi_startup_trace(HMI_TRACE_BSP_PANEL_INIT);
    assert(calls_a == 1 && last == HMI_TRACE_BSP_PANEL_INIT);
    hmi_startup_trace_install(sink_b, &ctx_b);                   /* replaced */
    hmi_startup_trace(HMI_TRACE_GFX_LCD_INIT);
    assert(calls_a == 1 && calls_b == 1 && last == HMI_TRACE_GFX_LCD_INIT);
    hmi_startup_trace_install(NULL, &ctx_b);                     /* removed */
    hmi_startup_trace(HMI_TRACE_GFX_LCD_INIT);
    assert(calls_b == 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / "t.c", Path(tmp) / "t"
            src.write_text(source, encoding="utf-8")
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", str(BSP), str(src),
                                 str(BSP / "hmi_startup_trace.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_hook_has_no_service_dependencies(self):
        for name in ("hmi_startup_trace.h", "hmi_startup_trace.c"):
            text = (BSP / name).read_text(encoding="utf-8")
            for line in (l.lower() for l in text.splitlines() if l.startswith("#include")):
                for banned in ("diagnostic", "logger", "esp_", "nvs", "gmr"):
                    self.assertNotIn(banned, line, f"{name}: {line}")


class CatalogTie(unittest.TestCase):
    def test_header_values_are_catalogued_checkpoints_of_the_right_group(self):
        by_id = {int(e["id"], 16): e for e in CATALOG["entries"]}
        self.assertGreaterEqual(len(TRACE), 27)
        for name, value in TRACE.items():
            entry = by_id.get(value)
            self.assertIsNotNone(entry, name)
            self.assertEqual(entry["kind"], "checkpoint", name)
            group = name.split("_", 1)[0]
            self.assertEqual(value >> 16, {"BSP": 2, "GFX": 3}[group], name)
            self.assertEqual(entry["name"], name, name)

    def test_every_bsp_and_graphics_checkpoint_has_a_trace(self):
        catalogued = {e["name"] for e in CATALOG["entries"]
                      if e["kind"] == "checkpoint" and int(e["id"], 16) >> 16 in (2, 3)}
        self.assertEqual(catalogued, set(TRACE))

    def test_every_trace_is_emitted_exactly_once_by_its_owner(self):
        sources = {"BSP": (BSP / "waveshare_rgb_lcd_port.c").read_text(encoding="utf-8"),
                   "GFX": (GFX / "graphics_port.c").read_text(encoding="utf-8")}
        for name in TRACE:
            self.assertEqual(sources[name.split("_", 1)[0]].count(f"hmi_startup_trace(HMI_TRACE_{name});"), 1, name)
        for group, text in sources.items():
            used = set(re.findall(r"hmi_startup_trace\(HMI_TRACE_([A-Z0-9_]+)\)", text))
            self.assertTrue(used and all(u.startswith(group + "_") for u in used), group)

    def test_trace_precedes_its_log_line(self):
        for path in (BSP / "waveshare_rgb_lcd_port.c", GFX / "graphics_port.c"):
            lines = path.read_text(encoding="utf-8").splitlines()
            for i, line in enumerate(lines):
                if "hmi_startup_trace(HMI_TRACE_" in line and "ESP_LOGI" in lines[i + 1]:
                    continue
                if "hmi_startup_trace(HMI_TRACE_" in line:
                    self.assertIn("BACKLIGHT_ENABLE", line)   # the only trace without a log line right after it

    def test_system_manager_installs_the_sink_before_graphics_start(self):
        text = (FW / "components/platform_services/system_manager/system_manager.c").read_text(encoding="utf-8")
        self.assertLess(text.index("hmi_startup_trace_install(trace_to_core,NULL)"), text.index("graphics_start(create_ui"))
        self.assertIn("hmi_dcore_checkpoint(core,id)", text)


if __name__ == "__main__":
    unittest.main()
