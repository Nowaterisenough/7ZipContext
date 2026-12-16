import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location("release_packages", Path(__file__).resolve().parents[1] / "scripts/ci/Merge-ReleasePackages.py")
packages = importlib.util.module_from_spec(spec)
spec.loader.exec_module(packages)


class ReleasePackagesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.source = Path(self.temporary.name) / "source"
        self.output = Path(self.temporary.name) / "release"
        self.source.mkdir()
        self.version = "1.2.3"
        self.commit = "a" * 40
        self.prefix = f"NestZip-{self.version}-windows-x64"
        self.setup = f"NestZip-{self.version}-windows-x64-Setup.exe"
        (self.source / self.setup).write_bytes(b"msvc-setup")
        for toolchain in ("msvc", "ucrt"):
            for suffix in (".msi", "-portable.zip"):
                (self.source / f"{self.prefix}-{toolchain}{suffix}").write_bytes(toolchain.encode() + suffix.encode())
            (self.source / f"build-info-{toolchain}.json").write_text(json.dumps({
                "version": self.version, "commit": self.commit, "toolchain": toolchain,
                "architecture": "x64", "qtVersion": "6.12.1", "dirtyWorkingTree": False,
                "compilerId": "MSVC" if toolchain == "msvc" else "GNU", "compilerVersion": "1.2.3",
                "portableSmokeTest": "passed",
            }))
            self.checksums(toolchain)

    def checksums(self, toolchain):
        names = [f"{self.prefix}-{toolchain}.msi", f"{self.prefix}-{toolchain}-portable.zip", f"build-info-{toolchain}.json"]
        if toolchain == "msvc":
            names.append(self.setup)
        (self.source / f"SHA256SUMS-{toolchain}.txt").write_text("\n".join(
            f"{packages.digest(self.source / name)}  {name}" for name in names) + "\n")

    def assemble(self):
        packages.assemble(self.source, self.output, self.version, self.commit)

    def test_transition_release_preserves_every_legacy_download(self):
        packages.assemble(self.source, self.output, self.version, self.commit, repository="Nowaterisenough/7ZipContext")
        legacy = f"7ZipContext-{self.version}-windows-x64"
        sums = (self.output / "SHA256SUMS.txt").read_text().splitlines()
        for suffix in (".msi", "-portable.zip"):
            for variant, source in (("", "msvc"), ("-msvc", "msvc"), ("-ucrt", "ucrt")):
                name = f"{legacy}{variant}{suffix}"
                original = self.output / f"{self.prefix}-{source}{suffix}"
                self.assertEqual((self.output / name).read_bytes(), original.read_bytes())
                self.assertIn(f"{packages.digest(original)}  {name}", sums)

    def test_renamed_release_only_ships_nestzip_packages(self):
        self.assemble()
        self.assertFalse(list(self.output.glob("7ZipContext-*")))
        checksums = (self.output / "SHA256SUMS.txt").read_text().splitlines()
        self.assertEqual(len(checksums), 8)
        self.assertEqual((self.output / self.setup).read_bytes(), b"msvc-setup")
        for line in checksums:
            checksum, name = line.split("  ", 1)
            self.assertEqual(checksum, packages.digest(self.output / name))

    def test_tampered_package_is_rejected_before_output(self):
        (self.source / f"{self.prefix}-ucrt.msi").write_bytes(b"damaged")
        with self.assertRaisesRegex(ValueError, "Checksum mismatch"):
            self.assemble()
        self.assertFalse(self.output.exists())

    def test_mismatched_identity_is_rejected_even_with_valid_hash(self):
        path = self.source / "build-info-ucrt.json"
        original = json.loads(path.read_text())
        for key, value in {"version": "1.2.4", "commit": "b" * 40, "toolchain": "msvc", "qtVersion": "6.13.0",
                           "compilerId": "MSVC", "dirtyWorkingTree": True, "portableSmokeTest": "failed"}.items():
            with self.subTest(key=key):
                path.write_text(json.dumps(original | {key: value}))
                self.checksums("ucrt")
                with self.assertRaisesRegex(ValueError, "identity"):
                    self.assemble()
                self.assertFalse(self.output.exists())

    def test_missing_variant_is_rejected(self):
        (self.source / "SHA256SUMS-ucrt.txt").unlink()
        with self.assertRaises(FileNotFoundError):
            self.assemble()
        self.assertFalse(self.output.exists())

    def test_duplicate_or_traversal_checksum_is_rejected(self):
        path = self.source / "SHA256SUMS-ucrt.txt"
        original = path.read_text()
        for extra in (original.splitlines()[0], "a" * 64 + "  ../other.msi"):
            path.write_text(original + extra + "\n")
            with self.assertRaisesRegex(ValueError, "checksum entry"):
                self.assemble()
            self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
