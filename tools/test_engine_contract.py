#!/usr/bin/env python3
"""Contract validation for shared engine.json (v1) and releases-v1.json."""
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class EngineContractTests(unittest.TestCase):
    def test_contract_schema_and_docs_exist(self):
        schema_path = ROOT / "catalog" / "engine-contract.schema.json"
        doc_path = ROOT / "docs" / "engine-contract.md"
        self.assertTrue(schema_path.is_file())
        self.assertTrue(doc_path.is_file())
        schema = json.loads(schema_path.read_text(encoding="utf-8"))
        self.assertIn("engine_manifest_v1", schema["$defs"])
        self.assertIn("releases_v1", schema["$defs"])
        required = set(schema["$defs"]["engine_manifest_v1"]["required"])
        for field in (
            "contract_version",
            "launcher_abi_min",
            "launcher_abi_max",
            "id",
            "display_name",
            "channel",
            "minecraft_version",
            "protocol_version",
            "data_version",
            "horizon_commit",
            "resource_schema",
            "archive_format",
            "entrypoint",
            "sha256",
            "capabilities",
        ):
            self.assertIn(field, required)

    def test_releases_v1_catalog(self):
        rel_path = ROOT / "catalog" / "releases-v1.json"
        self.assertTrue(rel_path.is_file())
        data = json.loads(rel_path.read_text(encoding="utf-8"))
        self.assertEqual(data["schema_version"], 1)
        self.assertIn(data["platform"], ("uwp", "wiiu"))
        self.assertEqual(data["launcher"]["abi_version"], 1)
        engines = {e["id"]: e for e in data["engines"]}
        self.assertIn("26.4.1", engines)
        self.assertIn("26.3", engines)
        self.assertTrue(engines["26.4.1"]["default"])
        self.assertEqual(engines["26.4.1"]["channel"], "latest")
        self.assertEqual(engines["26.4.1"]["data_version"], 5141)
        self.assertEqual(engines["26.3"]["channel"], "legacy-mods")
        self.assertEqual(engines["26.3"]["data_version"], 5023)
        for eng in engines.values():
            self.assertEqual(eng["resource_schema"], 7)
            self.assertEqual(eng["archive_format"], "hzdata-v2")
            self.assertLessEqual(eng["launcher_abi_min"], 1)
            self.assertGreaterEqual(eng["launcher_abi_max"], 1)
            self.assertTrue(eng.get("engine_version"))
            self.assertTrue(eng.get("release_tag", "").startswith(f"engine-{eng['minecraft_version']}-v"))
            self.assertIn(eng["release_tag"], eng["download_url"])
            self.assertIn(eng["release_tag"], eng.get("oracles_url", ""))
            self.assertIsInstance(eng.get("changelog", []), list)


if __name__ == "__main__":
    unittest.main()
