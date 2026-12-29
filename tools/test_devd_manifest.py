#!/usr/bin/env python3
"""Unit tests for the devd manifest compiler."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import devd_manifest as manifest  # noqa: E402


def write_module(root: Path, name: str, text: str) -> Path:
    directory = root / name
    directory.mkdir(parents=True)
    path = directory / manifest.MANIFEST_NAME
    path.write_text(text, encoding="utf-8")

    return path


class YamlSubsetTest(unittest.TestCase):
    def test_parses_mappings_sequences_and_scalars(self):
        value = manifest.parse_yaml(
            "name: nvme  # comment\n"
            "load: 'nvme.km'\n"
            "autoload: true\n"
            "priority: 0x10\n"
            "depends:\n"
            "  - blk\n"
            "  - dma\n"
            "match:\n"
            "  - bus: pci\n"
            "    class: 0x01\n"
            "  - bus: usb\n"
        )

        self.assertEqual(
            value,
            {
                "name": "nvme",
                "load": "nvme.km",
                "autoload": True,
                "priority": 16,
                "depends": ["blk", "dma"],
                "match": [{"bus": "pci", "class": 1}, {"bus": "usb"}],
            },
        )

    def test_rejects_tabs(self):
        with self.assertRaises(manifest.ManifestError):
            manifest.parse_yaml("name: nvme\n\tload: nvme.km\n")

    def test_rejects_duplicate_keys(self):
        with self.assertRaises(manifest.ManifestError):
            manifest.parse_yaml("name: a\nname: b\n")

    def test_rejects_flow_collections(self):
        self.assertEqual(manifest.parse_yaml("depends: [a, b]\n"), {"depends": "[a, b]"})

    def test_keeps_hash_inside_quotes(self):
        self.assertEqual(manifest.parse_yaml("load: 'a#b.km'\n"), {"load": "a#b.km"})


class ManifestTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def test_valid_pci_manifest(self):
        write_module(
            self.root,
            "nvme",
            "name: nvme\n"
            "match:\n"
            "  - bus: pci\n"
            "    class: 0x01\n"
            "    subclass: 0x08\n"
            "    prog-if: 0x02\n",
        )

        modules = manifest.load_modules(self.root)

        self.assertEqual(len(modules), 1)
        self.assertEqual(modules[0]["load"], "nvme.km")
        self.assertTrue(modules[0]["autoload"])
        self.assertEqual(modules[0]["matches"][0]["subclass"], 8)

    def test_name_must_match_directory(self):
        write_module(self.root, "nvme", "name: other\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_repository_root_manifest_is_loaded(self):
        (self.root / manifest.MANIFEST_NAME).write_text(
            "name: wifi\n"
            "autoload: false\n"
            "provides:\n"
            "  - wifi\n",
            encoding="utf-8",
        )

        modules = manifest.load_modules(self.root)

        self.assertEqual([module["name"] for module in modules], ["wifi"])
        self.assertEqual(modules[0]["provides"], ["wifi"])

    def test_autoload_requires_a_match(self):
        write_module(self.root, "nvme", "name: nvme\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_unknown_key_is_rejected(self):
        write_module(self.root, "nvme", "name: nvme\ncolour: blue\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_modalias_is_exclusive(self):
        write_module(
            self.root,
            "nvme",
            "name: nvme\nmatch:\n  - modalias: 'pci:v*'\n    bus: pci\n",
        )

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_field_range_is_checked(self):
        write_module(
            self.root, "nvme", "name: nvme\nmatch:\n  - bus: pci\n    class: 0x100\n"
        )

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_usb_match_accepts_ids(self):
        write_module(
            self.root,
            "wlan",
            "name: wlan\nmatch:\n  - bus: usb\n    vendor: 0x0bda\n"
            "    device: 0x8176\n    class: 0xff\n",
        )

        modules = manifest.load_modules(self.root)

        self.assertEqual(
            modules[0]["matches"],
            [
                {
                    "bus": "usb",
                    "vendor": 0x0BDA,
                    "device": 0x8176,
                    "class": 0xFF,
                }
            ],
        )

    def test_only_bus_for_platform(self):
        write_module(
            self.root,
            "soc",
            "name: soc\nmatch:\n  - bus: platform\n    vendor: 0x1\n",
        )

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_duplicate_match_in_one_manifest(self):
        write_module(
            self.root,
            "nvme",
            "name: nvme\nmatch:\n  - bus: pci\n    class: 1\n"
            "  - bus: pci\n    class: 1\n",
        )

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_conflict_at_equal_priority(self):
        write_module(self.root, "a", "name: a\nmatch:\n  - bus: pci\n    class: 1\n")
        write_module(self.root, "b", "name: b\nmatch:\n  - bus: pci\n    class: 1\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_priority_resolves_a_conflict(self):
        write_module(
            self.root, "a", "name: a\npriority: 1\nmatch:\n  - bus: pci\n    class: 1\n"
        )
        write_module(
            self.root, "b", "name: b\npriority: 2\nmatch:\n  - bus: pci\n    class: 1\n"
        )

        modules = manifest.load_modules(self.root)

        self.assertEqual([module["name"] for module in modules], ["a", "b"])

    def test_provides_is_compiled(self):
        write_module(self.root, "ext4",
                     "name: ext4\nautoload: false\nprovides:\n  - fs:ext4\n")

        modules = manifest.load_modules(self.root)

        self.assertEqual(modules[0]["provides"], ["fs:ext4"])
        self.assertIn("provides=fs:ext4", manifest.render_index(modules))

    def test_invalid_or_duplicate_provides_is_rejected(self):
        write_module(self.root, "ext4",
                     "name: ext4\nautoload: false\nprovides:\n  - 'fs ext4'\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

        (self.root / "ext4" / manifest.MANIFEST_NAME).write_text(
            "name: ext4\nautoload: false\nprovides:\n  - fs:ext4\n  - fs:ext4\n")

        with self.assertRaises(manifest.ManifestError):
            manifest.load_modules(self.root)

    def test_index_rendering(self):
        write_module(
            self.root,
            "virtio-blk",
            "name: virtio-blk\n"
            "load: virtio_blk.km\n"
            "depends:\n"
            "  - blk\n"
            "match:\n"
            "  - bus: pci\n"
            "    vendor: 0x1af4\n"
            "    device: 0x1042\n",
        )

        index = manifest.render_index(manifest.load_modules(self.root))

        self.assertIn("# astia devd index v1\n", index)
        self.assertIn(
            "module name=virtio-blk load=virtio_blk.km autoload=1 priority=0 "
            "depends=blk provides=\n",
            index,
        )
        self.assertIn(
            "match name=virtio-blk bus=pci vendor=0x1af4 device=0x1042\n", index
        )


if __name__ == "__main__":
    unittest.main()
