"""Offline checks of how a release is built and published. tools/release.sh runs in a
scratch checkout with stand-ins for the compilers, npm and gh; the workflows and the
systemd unit are read as they are."""
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WORKFLOWS = ROOT / ".github/workflows"
FLOOR = re.search(r"^set\(OPENPORT_MACOS_FLOOR ([\d.]+)\)$", (ROOT / "CMakeLists.txt").read_text(), re.M).group(1)
VERSION = re.search(r"^  VERSION ([\d.]+)$", (ROOT / "CMakeLists.txt").read_text(), re.M).group(1)
ARCHIVE = f"openport-{VERSION}-darwin-arm64.tar.gz"

# Each stand-in appends its name and arguments to $LOG. The libraries CMake finds are
# Homebrew's unless named, and built for macOS $BREW_MACOS.
STUBS = {
    "uname": 'case "$1" in -s) echo Darwin ;; -m) echo arm64 ;; esac',
    "npm": "",
    "npx": "",
    "ctest": "",
    "otool": '''
if [ "$1" = -L ]; then echo "$2:"; echo "	/usr/lib/libSystem.B.dylib (compatibility version 1.0.0)"; exit; fi
shift
for file in "$@"; do case "$file" in *homebrew*) echo "    minos $BREW_MACOS" ;; *) echo "    minos $BUILT_MACOS" ;; esac; done''',
    "cmake": '''
case "$1" in
  --build) exit ;;
  --install)
    [ "$#" -gt 2 ] || exit 0
    while [ "$1" != --prefix ]; do shift; done
    mkdir -p "$2/bin" "$2/share/openport/web"
    printf '#!/bin/sh\\necho openportd stub\\n' > "$2/bin/openportd"
    chmod +x "$2/bin/openportd"
    exit ;;
esac
[ "$2" = . ] || exit 0
mkdir -p "$4"
cache="$4/CMakeCache.txt"
{ echo OPENSSL_SSL_LIBRARY:FILEPATH=/opt/homebrew/libssl.a
  echo OPENSSL_CRYPTO_LIBRARY:FILEPATH=/opt/homebrew/libcrypto.a
  echo OPENPORT_ZSTD_LIBRARY:FILEPATH=/opt/homebrew/libzstd.a; } > "$cache"
for argument in "$@"; do
  case "$argument" in
    -DOPENSSL_*_LIBRARY=*|-DOPENPORT_ZSTD_LIBRARY=*)
      name="${argument%%=*}"; name="${name#-D}"
      sed "s|^$name:.*|$name:FILEPATH=${argument#*=}|" "$cache" > "$cache.new" && mv "$cache.new" "$cache" ;;
  esac
done''',
    # A release kept as files in $RELEASE; $LOSE names an asset whose upload does not land.
    "gh": '''
shift
command="$1"; shift 2
case "$command $*" in
  "view --json isDraft"*) [ -d "$RELEASE" ] || exit 1; echo true; exit ;;
  "view --json assets"*)
    case "$*" in *'select(.state == "uploaded")'*) ;; *) exit 9 ;; esac
    for file in "$RELEASE"/*; do echo "$(basename "$file") $(wc -c < "$file" | tr -d ' ')"; done
    exit ;;
esac
[ "$command" != edit ] || exit 0
mkdir -p "$RELEASE"
for file in "$@"; do
  case "$file" in */dist/RELEASE_NOTES.md) ;; */dist/*) [ "$(basename "$file")" = "$LOSE" ] || cp "$file" "$RELEASE/" ;; esac
done''',
}


class ReleaseScriptTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.root)
        self.checkout, self.bin = self.root / "checkout", self.root / "bin"
        self.log, self.release = self.root / "log", self.root / "release"
        for name in ["CMakeLists.txt", "README.md", "LICENSE", "THIRD_PARTY_NOTICES.txt", ".gitignore",
                     "tools/release.sh", "docs/install.md"]:
            (self.checkout / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, self.checkout / name)
        (self.checkout / "web").mkdir()
        self.bin.mkdir()
        for name, body in STUBS.items():
            stub = self.bin / name
            stub.write_text(f'#!/bin/bash\nprintf "%s\\n" "{name} $*" >> "$LOG"\n{body}\n')
            stub.chmod(0o755)
        git = ["git", "-C", str(self.checkout), "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
        for command in (["init", "-q"], ["add", "."], ["commit", "-qm", "Release"]):
            subprocess.run([*git, *command], check=True, capture_output=True)

    def run_release(self, *args, brew="27.0", built=FLOOR, lose=""):
        self.log.write_text("")
        environment = {**os.environ, "PATH": f"{self.bin}{os.pathsep}{os.environ['PATH']}", "LOG": str(self.log),
                       "BREW_MACOS": brew, "BUILT_MACOS": built, "RELEASE": str(self.release), "LOSE": lose}
        environment.pop("MACOSX_DEPLOYMENT_TARGET", None)
        # The system's own bash: macOS ships 3.2, where an empty array is an unset variable.
        result = subprocess.run(["/bin/bash", str(self.checkout / "tools/release.sh"), "--no-docker", *args],
                                capture_output=True, text=True, env=environment)
        self.calls = self.log.read_text().splitlines()
        return result

    def ran(self, prefix):
        return [call for call in self.calls if call.startswith(prefix)]

    def sources(self, tampered=False, listed=("openssl-3.9.9.tar.gz", "zstd-1.9.9.tar.gz")):
        """A --deps-dir whose OpenSSL has a Configure and makefile that record what they are given."""
        configure = f'''#!/bin/sh
echo "Configure $* target=$MACOSX_DEPLOYMENT_TARGET" >> "{self.log}"
printf 'all:\\n\\t@true\\ninstall_sw:\\n\\t@mkdir -p $(DESTDIR)/usr/lib && touch $(DESTDIR)/usr/lib/libssl.a\\n' > Makefile
'''
        directory = self.root / "sources"
        directory.mkdir()
        files = {"openssl-3.9.9.tar.gz": ("openssl-3.9.9/Configure", configure),
                 "zstd-1.9.9.tar.gz": ("zstd-1.9.9/build/cmake/CMakeLists.txt", "")}
        sums = []
        for name, (member, text) in files.items():
            with tarfile.open(directory / name, "w:gz") as archive:
                entry = tarfile.TarInfo(member)
                entry.size, entry.mode = len(text), 0o755
                archive.addfile(entry, io.BytesIO(text.encode()))
            digest = hashlib.sha256((directory / name).read_bytes()).hexdigest()
            if name in listed:
                sums.append(f"{digest} *{name}\n")
        (directory / "SHA256SUMS").write_text("".join(sums))
        if tampered:
            with (directory / "zstd-1.9.9.tar.gz").open("ab") as archive:
                archive.write(b"\0")
        return directory

    def test_publish_stops_before_building_when_the_archive_cannot_be_attached(self):
        result = self.run_release("--publish")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(f"built for macOS 27.0, newer than the archive's macOS {FLOOR}", result.stderr)
        self.assertIn("--deps-dir builds both from source", result.stderr)
        self.assertEqual(self.ran("cmake --build"), [])
        self.assertEqual(self.ran("gh"), [])

    def test_a_newer_mac_still_builds_and_tests_the_engine_without_an_archive(self):
        result = self.run_release()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(self.ran("ctest")), 1)
        self.assertEqual(sorted(path.name for path in (self.checkout / "dist").iterdir()), ["RELEASE_NOTES.md"])
        self.assertEqual(self.ran("gh"), [])

    def test_publish_leaves_a_draft_that_holds_the_archive_and_its_checksum(self):
        for call in ("gh release create", "gh release upload"):  # a new draft, then the same one refreshed
            with self.subTest(call=call):
                result = self.run_release("--publish", brew=FLOOR)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(len(self.ran(call)), 1)
                self.assertEqual(sorted(path.name for path in self.release.iterdir()), ["SHA256SUMS", ARCHIVE])
                digest = hashlib.sha256((self.release / ARCHIVE).read_bytes()).hexdigest()
                self.assertEqual((self.release / "SHA256SUMS").read_text().split(), [digest, ARCHIVE])
                self.assertIn(f"holds {ARCHIVE} SHA256SUMS.", result.stdout)
                # Only a person publishes it.
                self.assertTrue(all("--draft " in call for call in self.ran("gh release create")))
                self.assertFalse(any("--draft=false" in call for call in self.calls))

    def test_a_draft_missing_a_file_is_an_error(self):
        for lost in (ARCHIVE, "SHA256SUMS"):
            with self.subTest(lost=lost):
                shutil.rmtree(self.release, ignore_errors=True)
                result = self.run_release("--publish", brew=FLOOR, lose=lost)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f"does not hold all of {lost}", result.stderr)
                self.assertNotIn("Publish it on GitHub", result.stdout)

    def test_deps_dir_builds_openssl_and_zstd_for_the_floor(self):
        result = self.run_release("--publish", "--deps-dir", str(self.sources()))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        configure, = self.ran("Configure")
        self.assertIn(f"target={FLOOR}", configure)
        self.assertIn("darwin64-arm64-cc no-shared", configure)
        # libcrypto must not look for its configuration or modules under this checkout.
        self.assertIn("--prefix=/usr --openssldir=/etc/ssl", configure)
        self.assertNotIn(str(self.checkout), configure)
        prefix = self.checkout / "build-release-deps/root/usr"
        self.assertTrue((prefix / "lib/libssl.a").exists())
        engine, = self.ran("cmake -S . ")
        for argument in (f"-DCMAKE_OSX_DEPLOYMENT_TARGET={FLOOR}", f"-DOPENSSL_SSL_LIBRARY={prefix}/lib/libssl.a",
                         f"-DOPENSSL_CRYPTO_LIBRARY={prefix}/lib/libcrypto.a", f"-DOPENPORT_ZSTD_LIBRARY={prefix}/lib/libzstd.a"):
            self.assertIn(argument, engine)
        self.assertTrue((self.release / ARCHIVE).exists())
        # A later run without it looks for the libraries again instead of keeping these.
        self.assertLess(engine.index("-U OPENSSL_*"), engine.index("-DOPENSSL_SSL_LIBRARY="))
        status = subprocess.run(["git", "status", "--porcelain"], cwd=self.checkout, capture_output=True, text=True, check=True)
        self.assertEqual(status.stdout, "")

    def test_deps_dir_libraries_newer_than_the_floor_are_refused(self):
        result = self.run_release("--deps-dir", str(self.sources()), built="99.0")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("built for macOS 99.0", result.stderr)
        self.assertEqual(self.ran("cmake --build " + str(self.checkout / "build-release") + " "), [])

    def test_deps_dir_refuses_a_source_its_checksums_do_not_cover(self):
        cases = {"tampered": {"tampered": True}, "unlisted": {"listed": ("openssl-3.9.9.tar.gz",)}}
        for name, options in cases.items():
            with self.subTest(name):
                directory = self.sources(**options)
                self.addCleanup(shutil.rmtree, directory, ignore_errors=True)
                result = self.run_release("--deps-dir", str(directory))
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("zstd-1.9.9.tar.gz does not match one checksum", result.stderr)
                self.assertEqual(self.ran("npm") + self.ran("cmake") + self.ran("Configure"), [])
                shutil.rmtree(directory)

    def test_deps_dir_needs_exactly_one_of_each_source(self):
        directory = self.sources()
        shutil.copy2(directory / "openssl-3.9.9.tar.gz", directory / "openssl-3.9.8.tar.gz")
        result = self.run_release("--deps-dir", str(directory))
        self.assertEqual(result.returncode, 1)
        self.assertIn("needs exactly one openssl-*.tar.gz", result.stderr)


def jobs(workflow):
    """The workflow's text before its jobs, and each job's text by name."""
    head, body = (WORKFLOWS / workflow).read_text().split("\njobs:\n", 1)
    parts = re.split(r"^  ([\w-]+):\n", body, flags=re.M)
    return head, dict(zip(parts[1::2], parts[2::2]))


class ReleaseWorkflowTest(unittest.TestCase):
    def test_only_the_job_that_runs_no_build_can_change_the_release(self):
        head, parts = jobs("release-assets.yml")
        self.assertIn("\npermissions:\n  contents: read\n", head)
        self.assertNotIn("GH_TOKEN", head)
        self.assertEqual(set(parts), {"linux", "macos", "attach"})
        for name in ("linux", "macos"):
            with self.subTest(job=name):
                self.assertNotIn("permissions:", parts[name])
                self.assertNotIn("gh release upload", parts[name])
                self.assertEqual(parts[name].count("actions/checkout@"), parts[name].count("persist-credentials: false"))
        attach = parts["attach"]
        self.assertIn("    permissions:\n      contents: write\n", attach)
        for code in ("actions/checkout", "npm", "pip", "brew", "docker", "tools/"):
            self.assertNotIn(code, attach.split("    steps:\n")[1])

    def test_pip_installs_only_pinned_packages(self):
        _, parts = jobs("release-assets.yml")
        install, = re.findall(r"pip\" install ((?:.*\\\n)*.*)\n", parts["linux"])
        words = install.replace("\\\n", " ").split()
        self.assertIn("--no-deps", words)
        for package in (word for word in words if not word.startswith("--")):
            self.assertRegex(package, r"^[\w-]+==[\d.]+$")

    def test_each_pushed_digest_runs_before_a_tag_names_it(self):
        _, parts = jobs("image.yml")
        build, merge = parts["build"], parts["merge"]
        push, smoke = build.index("push-by-digest=true"), build.index('"$IMAGE@$DIGEST"')
        self.assertLess(push, smoke)
        self.assertLess(smoke, build.index("Keep the digest"))
        for check in ("curl -fsS http://127.0.0.1:8080/api/status > /dev/null\n", "python3 tools/smoke_trade.py"):
            self.assertIn(check, build[smoke:])
        self.assertIn("runner: ubuntu-24.04-arm", build)
        self.assertNotIn("imagetools create", build)
        self.assertIn("    needs: build\n", merge)
        self.assertNotIn("if:", merge.split("    steps:\n")[0])
        self.assertIn("type=raw,value=latest", merge)


class ServiceUnitTest(unittest.TestCase):
    def test_a_start_that_keeps_failing_stops(self):
        # systemd reads the limits from [Unit]; they work only if RestartSec can reach them.
        sections = dict(re.findall(r"^\[(\w+)\]\n(.*?)(?=^\[|\Z)", (ROOT / "packaging/openport.service").read_text(), re.M | re.S))
        interval = int(re.search(r"^StartLimitIntervalSec=(\d+)$", sections["Unit"], re.M).group(1))
        burst = int(re.search(r"^StartLimitBurst=(\d+)$", sections["Unit"], re.M).group(1))
        restart = int(re.search(r"^RestartSec=(\d+)$", sections["Service"], re.M).group(1))
        self.assertIn("Restart=on-failure\n", sections["Service"])
        # Room for starts that take half a minute to fail.
        self.assertGreater(interval, burst * (restart + 30))


class DocsTest(unittest.TestCase):
    """The README and docs that every archive and package carries."""
    # Flags of the tools the docs also run: Docker, Homebrew, systemctl, GoogleTest and Tailscale.
    OTHERS = {"--benchmark", "--bg", "--custom-remote", "--entrypoint", "--gtest", "--now", "--user", "--volumes"}

    def test_they_name_only_flags_that_exist(self):
        flags = re.compile(r"(?<![\w-])--[a-z][a-z0-9-]+")
        accepted = set(self.OTHERS)
        for folder in ("apps", "bench", "src", "tools", "python/src"):
            for path in (ROOT / folder).rglob("*"):
                if path.suffix in {".cpp", ".hpp", ".mjs", ".py", ".sh"} and path != Path(__file__).resolve():
                    accepted.update(flags.findall(path.read_text()))
        for path in [ROOT / "README.md", *sorted((ROOT / "docs").glob("*.md"))]:
            with self.subTest(path=path.name):
                self.assertEqual(set(flags.findall(path.read_text())) - accepted, set())


if __name__ == "__main__":
    unittest.main()
