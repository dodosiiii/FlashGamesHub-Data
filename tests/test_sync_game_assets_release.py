import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / ".github" / "scripts"))
import sync_game_assets_release as catalog_sync


class CatalogReleaseSyncTests(unittest.TestCase):
    def test_updates_hashes_hub_release_and_aligns_catalog_copies(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            directory = Path(temporary_directory)
            catalog_path = directory / "catalog.json"
            data_catalog_path = directory / "data" / "catalog.json"
            hub_manifest_path = directory / "hub.json"
            data_hub_manifest_path = directory / "data" / "hub.json"
            data_catalog_path.parent.mkdir()
            root_catalog = {
                "schema_version": 1,
                "catalog_version": 4,
                "updated_at": "2025-01-01",
                "games": [
                    {
                        "id": "sample",
                        "name": "Sample",
                        "status": "available",
                        "file_type": "3dsx",
                        "version": "1.0.0",
                        "cia_url": "https://github.com/dodosiiii/FlashGamesHub-Data/releases/download/games/sample-1.0.0.cia",
                    },
                    {"id": "root-only", "name": "Root entry", "status": "coming_soon"},
                ],
            }
            stale_data_catalog = {
                **root_catalog,
                "games": root_catalog["games"][:1],
            }
            catalog_path.write_text(json.dumps(root_catalog), encoding="utf-8")
            data_catalog_path.write_text(json.dumps(stale_data_catalog), encoding="utf-8")
            hub_manifest = {
                "schema_version": 1,
                "published": True,
                "latest_version": "0.4.2",
                "minimum_supported_version": "0.4.0",
                "cia_url": "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/FlashGamesHub.cia",
                "sha256": "D" * 64,
                "release_notes": "Old release",
            }
            hub_manifest_path.write_text(json.dumps(hub_manifest), encoding="utf-8")
            data_hub_manifest_path.write_text(
                json.dumps({**hub_manifest, "latest_version": "0.4.1"}),
                encoding="utf-8",
            )

            base_url = f"https://github.com/{catalog_sync.REPO}/releases/download/{catalog_sync.TAG}/"
            sha_3dsx = "a" * 64
            sha_cia = "B" * 64
            release = {
                "draft": False,
                "assets": [
                    {
                        "name": "sample-1.1.0.game.json",
                        "browser_download_url": "https://example.test/sample.json",
                    },
                    {
                        "name": "sample-1.1.0.3dsx",
                        "browser_download_url": base_url + "sample-1.1.0.3dsx",
                        "digest": f"sha256:{sha_3dsx}",
                        "size": 1234,
                    },
                    {
                        "name": "sample-1.1.0.cia",
                        "browser_download_url": base_url + "sample-1.1.0.cia",
                        "digest": f"sha256:{sha_cia}",
                        "size": 2345,
                    },
                ],
            }
            sidecar = {
                "id": "sample",
                "version": "1.1",
                "name": "Sample",
                "status": "available",
                "compatibility": {"3ds": "supported", "new_3ds": "supported"},
            }
            hub_release = {
                "tag_name": "V0.4.3",
                "draft": False,
                "prerelease": False,
                "body": "",
                "assets": [{
                    "name": "FlashGamesHub.cia",
                    "browser_download_url": (
                        f"https://github.com/{catalog_sync.REPO}/releases/download/"
                        "V0.4.3/FlashGamesHub.cia"
                    ),
                    "digest": f"sha256:{'c' * 64}",
                    "size": 1234567,
                }],
            }

            def fake_get_json(url):
                if url == catalog_sync.API:
                    return release
                if url == catalog_sync.HUB_RELEASE_API:
                    return hub_release
                return sidecar

            with (
                patch.object(catalog_sync, "PATHS", (catalog_path, data_catalog_path)),
                patch.object(
                    catalog_sync,
                    "HUB_MANIFEST_PATHS",
                    (hub_manifest_path, data_hub_manifest_path),
                ),
                patch.object(
                    catalog_sync,
                    "get_json",
                    side_effect=fake_get_json,
                ),
            ):
                catalog_sync.sync()
                first_hub_manifest = hub_manifest_path.read_bytes()
                catalog_sync.sync()

            root_bytes = catalog_path.read_bytes()
            self.assertEqual(root_bytes, data_catalog_path.read_bytes())
            updated = json.loads(root_bytes)
            self.assertEqual(updated["catalog_version"], 5)
            self.assertIn("root-only", {game["id"] for game in updated["games"]})
            sample = next(game for game in updated["games"] if game["id"] == "sample")
            self.assertEqual(sample["version"], "1.1.0")
            self.assertEqual(sample["sha256"], sha_3dsx)
            self.assertEqual(sample["cia_sha256"], sha_cia.lower())
            self.assertEqual(sample["size_bytes"], 1234)
            self.assertEqual(sample["cia_size_bytes"], 2345)
            hub_manifest = json.loads(first_hub_manifest)
            self.assertEqual(hub_manifest["latest_version"], "0.4.3")
            self.assertEqual(
                hub_manifest["cia_url"],
                f"https://github.com/{catalog_sync.REPO}/releases/download/V0.4.3/FlashGamesHub.cia",
            )
            self.assertEqual(hub_manifest["sha256"], "C" * 64)
            self.assertEqual(hub_manifest["release_notes"], "Update to Hub v0.4.3.")
            self.assertEqual(hub_manifest_path.read_bytes(), first_hub_manifest)
            self.assertEqual(data_hub_manifest_path.read_bytes(), first_hub_manifest)


if __name__ == "__main__":
    unittest.main()
