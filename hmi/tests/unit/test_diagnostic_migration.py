"""System Manager / app_main migration to stable diagnostic IDs (#56, increment 3a)."""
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
DIAG = FW / "components" / "platform_services" / "diagnostics"
SYSTEM = FW / "components" / "platform_services" / "system_manager" / "system_manager.c"
MAIN = FW / "main" / "main.c"
CATALOG = json.loads((FW / "architecture" / "diagnostic_ids.json").read_text(encoding="utf-8"))
BY_NAME = {e["name"]: e for e in CATALOG["entries"]}


def header_ids():
    text = (DIAG / "include" / "diagnostic_ids.h").read_text(encoding="utf-8")
    return {n: int(v, 16) for n, v in re.findall(r"HMI_DID_([A-Z0-9_]+)\s*=\s*(0x[0-9A-Fa-f]+)", text)}


class IdHeader(unittest.TestCase):
    def test_header_matches_catalog_both_ways(self):
        expected = {e["name"]: int(e["id"], 16) for e in CATALOG["entries"]}
        self.assertEqual(header_ids(), expected)

    def test_firmware_uses_only_catalogued_ids(self):
        known = set(header_ids())
        for path in (SYSTEM, MAIN, DIAG / "diagnostic_legacy.c"):
            used = set(re.findall(r"HMI_DID_([A-Z0-9_]+)", path.read_text(encoding="utf-8")))
            self.assertLessEqual(used, known, path.name)
        self.assertIn("SYS_STARTUP_BEGIN", set(re.findall(r"HMI_DID_([A-Z0-9_]+)", SYSTEM.read_text(encoding="utf-8"))))


class LegacyMapping(unittest.TestCase):
    def test_function_matches_catalog_and_rejects_everything_else(self):
        mapped = {(m["source"], m["code"]): next(e for e in CATALOG["entries"] if e["id"] == m["id"])["name"]
                  for m in CATALOG["legacy"]}
        checks = []
        for source in CATALOG["legacy_sources"]:
            for code in range(0, 8):
                name = mapped.get((source, code))
                expect = f"HMI_DID_{name}" if name else "0"
                checks.append(f"assert(hmi_dcore_legacy_id(HMI_DIAG_{source}, {code}u) == {expect});")
        source = ('#include "diagnostic_legacy.h"\n#include "diagnostic_ids.h"\n#include <assert.h>\n'
                  "int main(void) {\n" + "\n".join(checks) +
                  "\nassert(hmi_dcore_legacy_id((hmi_diag_source_t)0, 1u) == 0);\n"
                  "assert(hmi_dcore_legacy_id((hmi_diag_source_t)99, 1u) == 0);\nreturn 0; }\n")
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / "t.c", Path(tmp) / "t"
            src.write_text(source, encoding="utf-8")
            cc = shlex.split(os.environ.get("CC", "cc"))
            subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", str(DIAG / "include"),
                                 str(src), str(DIAG / "diagnostic_legacy.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


class Producers(unittest.TestCase):
    text = SYSTEM.read_text(encoding="utf-8")

    def legacy_names(self):
        by_id = {e["id"]: e for e in CATALOG["entries"]}
        codes = {"BOOT": 1, "SOURCE_LOST": 2, "DIRECTORY_LAYOUT": 3, "TASK": 4}
        return {(m["source"], m["code"]): by_id[m["id"]] for m in CATALOG["legacy"]}, codes

    def test_every_producer_pair_is_mapped_and_context_matches_schema(self):
        mapping, codes = self.legacy_names()
        calls = re.findall(r"\b(fault_detail|fault)\(HMI_DIAG_([A-Z]+),HMI_DIAG_ERR_([A-Z_]+),HMI_DIAG_[A-Z]+(,&\(const int32_t\))?", self.text)
        self.assertGreaterEqual(len(calls), 7)
        for func, source, code, detail in calls:
            entry = mapping.get((source, codes[code]))
            self.assertIsNotNone(entry, f"{source}/{code} has no legacy mapping")
            wants_detail = [f["type"] for f in entry["context"]] == ["i32"]
            self.assertEqual(bool(detail), wants_detail, f"{entry['name']}: context does not match its schema")
            self.assertEqual(func == "fault_detail", bool(detail))
        observed = re.findall(r"observe_fault\([a-z_]+,&[a-z_]+,HMI_DIAG_ERR_([A-Z_]+)\)", self.text)
        self.assertEqual(sorted(observed), ["DIRECTORY_LAYOUT", "SOURCE_LOST"])
        for code in observed:
            self.assertIn(("COMMUNICATION", codes[code]), mapping)

    def test_all_mapped_dtcs_have_a_producer(self):
        mapping, codes = self.legacy_names()
        produced = {(s, codes[c]) for _, s, c in re.findall(
            r"\b(fault_detail|fault)\(HMI_DIAG_([A-Z]+),HMI_DIAG_ERR_([A-Z_]+),", self.text)}
        produced |= {("COMMUNICATION", codes[c]) for c in re.findall(r"observe_fault\([a-z_]+,&[a-z_]+,HMI_DIAG_ERR_([A-Z_]+)\)", self.text)}
        self.assertEqual(produced, set(mapping))

    def test_startup_checkpoints_are_ordered(self):
        start = self.text[self.text.index("void system_manager_start"):]
        order = re.findall(r"hmi_dcore_checkpoint\(core,HMI_DID_([A-Z_]+)\)", start)
        self.assertEqual(order, ["SYS_STARTUP_BEGIN", "SYS_GRAPHICS_START", "SYS_STARTUP_COMPLETE"])
        ui = self.text[self.text.index("static bool create_ui"):self.text.index("void system_manager_start")]
        self.assertEqual(re.findall(r"HMI_DID_([A-Z_]+)", ui), ["SYS_UI_CREATE_BEGIN", "SYS_UI_CREATE_DONE"])

    def test_core_is_initialized_before_system_manager(self):
        main = MAIN.read_text(encoding="utf-8")
        order = [main.index(x) for x in ("logger_early_init()", "diagnostics_global()", "diagnostic_core_early_init()",
                                         "HMI_DID_APP_ENTRY", "system_manager_start()")]
        self.assertEqual(order, sorted(order))

    def test_adapter_is_target_only_and_conservative(self):
        adapter = (DIAG / "diagnostic_core_esp.c").read_text(encoding="utf-8")
        self.assertIn("RTC_NOINIT_ATTR", adapter)
        self.assertRegex(adapter, r"default:\s*return HMI_DCORE_RESET_UNSUPPORTED")
        for banned in ("nvs", "flash", "malloc", "logger"):
            self.assertNotIn(banned, adapter.lower())


if __name__ == "__main__":
    unittest.main()
