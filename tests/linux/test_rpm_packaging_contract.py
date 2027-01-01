import os
import platform
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
BUILD_RPM_SH = REPO_ROOT / "linux" / "packaging" / "rpm" / "build-rpm.sh"
SPEC_PATH = REPO_ROOT / "linux" / "packaging" / "rpm" / "tailremote.spec"


def _write_exe(path: Path, content: str) -> None:
    path.write_text(textwrap.dedent(content).lstrip("\n"), encoding="utf-8")
    path.chmod(0o755)


def _host_rpm_arch() -> str:
    machine = platform.machine().lower()
    if machine in ("x86_64", "amd64"):
        return "x86_64"
    if machine in ("aarch64", "arm64"):
        return "aarch64"
    return machine


def _build_real_stub_elf(path: Path) -> bool:
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        return False
    src = path.with_suffix(".c")
    src.write_text("int main(void) { return 0; }\n", encoding="utf-8")
    proc = subprocess.run([cc, "-O2", "-o", str(path), str(src)], capture_output=True)
    return proc.returncode == 0 and path.is_file()


class RpmPackagingContractTest(unittest.TestCase):
    def test_spec_declares_expected_deps_and_files(self) -> None:
        spec = SPEC_PATH.read_text(encoding="utf-8")
        for req in ("curl", "libcurl", "libwayland-cursor", "libxkbcommon", "cairo", "pango"):
            self.assertIn(f"Requires:       {req}", spec)
        for rec in (
            "libva",
            "xdg-desktop-portal",
            "wl-clipboard",
            "(x264-libs or openh264)",
            "mesa-libgbm",
            "libglvnd-egl",
            "(libglvnd-opengl or libglvnd-glx)",
            "pam-libs",
        ):
            self.assertIn(f"Recommends:     {rec}", spec)
        self.assertIn("%ifarch x86_64", spec)
        self.assertIn("Recommends:     (intel-media-driver or libva-intel-media-driver)", spec)
        self.assertIn("Suggests:       tailscale", spec)
        self.assertIn("Suggests:       libnotify", spec)
        self.assertIn("Suggests:       libkscreen", spec)
        self.assertIn("Suggests:       xorg-x11-drv-nvidia-cuda-libs", spec)
        self.assertIn("firewall-cmd --reload", spec)
        self.assertIn("%preun", spec)
        self.assertIn("systemd-update-helper", spec)
        for fpath in (
            "%{_bindir}/tailremote",
            "%{_userunitdir}/tailremote-host.service",
            "%{_prefix}/lib/firewalld/services/tailremote.xml",
            "%{_datadir}/tailremote/",
            "%{_datadir}/applications/tailremote.desktop",
            "%{_datadir}/icons/hicolor/scalable/apps/tailremote.svg",
        ):
            self.assertIn(fpath, spec)

    def test_build_rpm_prerelease_version_normalization(self) -> None:
        with tempfile.TemporaryDirectory(prefix="tailremote-rpm-stub-") as tmp:
            root = Path(tmp)
            stub_bin = root / "stub-bin"
            out_dir = root / "out"
            stub_bin.mkdir()
            out_dir.mkdir()
            capture = root / "rpmbuild-args.txt"

            dummy_bin = root / "tailremote"
            dummy_bin.write_bytes(b"#!/bin/sh\nexit 0\n")
            dummy_bin.chmod(0o755)

            _write_exe(stub_bin / "strip", "#!/bin/sh\nexit 0\n")
            _write_exe(
                stub_bin / "rpmbuild",
                f"""
                #!/usr/bin/env python3
                import os, sys
                from pathlib import Path
                args = sys.argv[1:]
                Path("{capture}").write_text("\\n".join(args), encoding="utf-8")
                topdir = ver = rel = arch = None
                i = 0
                while i < len(args):
                    if args[i] == "--define" and i + 1 < len(args):
                        kv = args[i + 1]
                        if kv.startswith("_topdir "):
                            topdir = kv.split(" ", 1)[1]
                        elif kv.startswith("tr_version "):
                            ver = kv.split(" ", 1)[1]
                        elif kv.startswith("tr_release "):
                            rel = kv.split(" ", 1)[1]
                        elif kv.startswith("tr_arch "):
                            arch = kv.split(" ", 1)[1]
                        i += 2
                    else:
                        i += 1
                out = Path(topdir) / "RPMS" / arch / f"tailremote-{{ver}}-{{rel}}.{{arch}}.rpm"
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(b"rpm-stub")
                """,
            )

            env = os.environ.copy()
            env["PATH"] = f"{stub_bin}:{env.get('PATH', '')}"

            for arch in ("x86_64", "aarch64"):
                with self.subTest(arch=arch):
                    proc = subprocess.run(
                        [
                            "bash",
                            str(BUILD_RPM_SH),
                            "--binary",
                            str(dummy_bin),
                            "--version",
                            "v2.6.1-rc.1",
                            "--arch",
                            arch,
                            "--out-dir",
                            str(out_dir),
                            "--source-dir",
                            str(REPO_ROOT),
                        ],
                        env=env,
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    self.assertEqual(proc.returncode, 0, f"{proc.stdout}\n{proc.stderr}")
                    rpm_path = out_dir / f"tailremote-2.6.1~rc.1-1.{arch}.rpm"
                    self.assertTrue(rpm_path.is_file(), f"Expected RPM at {rpm_path}")
                    args_text = capture.read_text(encoding="utf-8")
                    self.assertIn("tr_version 2.6.1~rc.1", args_text)
                    self.assertIn(f"tr_arch {arch}", args_text)

    @unittest.skipUnless(shutil.which("rpmbuild") and shutil.which("rpm"), "rpmbuild/rpm not installed")
    def test_real_rpmbuild_host_arch(self) -> None:
        host_arch = _host_rpm_arch()
        if host_arch not in ("x86_64", "aarch64"):
            self.skipTest(f"Unsupported host RPM arch: {host_arch}")

        with tempfile.TemporaryDirectory(prefix="tailremote-rpm-real-") as tmp:
            root = Path(tmp)
            out_dir = root / "out"
            out_dir.mkdir()
            stub_bin = root / "tailremote"
            if not _build_real_stub_elf(stub_bin):
                self.skipTest("No C compiler available for real rpmbuild ELF test")

            proc = subprocess.run(
                [
                    "bash",
                    str(BUILD_RPM_SH),
                    "--binary",
                    str(stub_bin),
                    "--version",
                    "2.6.1-ci",
                    "--arch",
                    host_arch,
                    "--out-dir",
                    str(out_dir),
                    "--source-dir",
                    str(REPO_ROOT),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, f"{proc.stdout}\n{proc.stderr}")
            rpm_path = out_dir / f"tailremote-2.6.1~ci-1.{host_arch}.rpm"
            self.assertTrue(rpm_path.is_file(), f"Expected RPM at {rpm_path}")

            files = subprocess.run(
                ["rpm", "-qp", "--list", str(rpm_path)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout.splitlines()
            for expected in (
                "/usr/bin/tailremote",
                "/usr/lib/systemd/user/tailremote-host.service",
                "/usr/lib/firewalld/services/tailremote.xml",
                "/usr/share/applications/tailremote.desktop",
                "/usr/share/icons/hicolor/scalable/apps/tailremote.svg",
                "/usr/share/tailremote/web/index.html",
                "/usr/share/tailremote/waybar-tailremote.sh",
            ):
                self.assertIn(expected, files)

            reqs = subprocess.run(
                ["rpm", "-qp", "--requires", str(rpm_path)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout.splitlines()
            for req in ("curl", "libcurl", "libwayland-cursor", "libxkbcommon", "cairo", "pango"):
                self.assertIn(req, reqs)

            recs = subprocess.run(
                ["rpm", "-qp", "--recommends", str(rpm_path)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout.splitlines()
            for rec in (
                "libva",
                "xdg-desktop-portal",
                "wl-clipboard",
                "(x264-libs or openh264)",
                "mesa-libgbm",
                "libglvnd-egl",
                "(libglvnd-opengl or libglvnd-glx)",
                "pam-libs",
            ):
                self.assertIn(rec, recs)
            if host_arch == "x86_64":
                self.assertIn("(intel-media-driver or libva-intel-media-driver)", recs)
            else:
                self.assertNotIn("(intel-media-driver or libva-intel-media-driver)", recs)

            scripts = subprocess.run(
                ["rpm", "-qp", "--scripts", str(rpm_path)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout
            self.assertIn("firewall-cmd --reload", scripts)
            self.assertIn("systemd-update-helper", scripts)


if __name__ == "__main__":
    unittest.main()
