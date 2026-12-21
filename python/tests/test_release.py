# Copyright (c) 2026 OpenPort contributors. MIT License.
"""Guard the client's identity: installs come from tagged GitHub sources, not PyPI."""
import re
import tomllib

from conftest import ROOT


def test_distribution_name_is_distinct_from_the_import_package():
    project = tomllib.loads((ROOT / "python/pyproject.toml").read_text())["project"]
    # "openport" on PyPI is an unrelated project; the import package stays openport.
    assert project["name"] == "openport-client"
    assert (ROOT / "python/src/openport/__init__.py").exists()


def test_readme_installs_the_current_version_from_its_tag():
    version = tomllib.loads((ROOT / "python/pyproject.toml").read_text())["project"]["version"]
    readme = (ROOT / "python/README.md").read_text()
    assert f"git+https://github.com/armanruzgar/openport@python-v{version}#subdirectory=python" in readme
    assert "pip install openport-client" not in readme, "The client is not on PyPI"


def test_the_client_has_every_method_the_readme_documents():
    # The README of a tag documents that tag's client: python-v0.2.0's lacked some of them.
    from openport import Client
    readme = (ROOT / "python/README.md").read_text()
    table = readme.split("| Methods | HTTP routes |\n", 1)[1].split("\n\n", 1)[0]
    parity = readme.split("Client parity includes ", 1)[1].split(".\n", 1)[0]
    named = [cell for row in table.splitlines()[1:] for cell in re.findall(r"`(\w+)[`(]", row.split("|")[1])]
    named += re.findall(r"`(\w+)[`(]", parity) + re.findall(r"\bclient\.(\w+)\(", readme)
    assert {"place_order", "subscribe", "notification_history", "step_replay", "verify_replay"} <= set(named)
    assert [name for name in named if not callable(getattr(Client, name, None))] == []


def test_no_install_metadata_is_tracked():
    # An editable install writes *.egg-info beside the sources. A tracked copy goes stale
    # and shows a phantom distribution to anything that puts src on sys.path, as pytest does.
    import subprocess
    import pytest
    if not (ROOT / ".git").exists():
        pytest.skip("not a git checkout")
    tracked = subprocess.run(["git", "ls-files", "--", "*.egg-info/*"], cwd=ROOT,
                             capture_output=True, text=True, check=True).stdout
    assert tracked == ""
    ignored = subprocess.run(["git", "check-ignore", "--no-index", "-q", "python/src/openport_client.egg-info/PKG-INFO"],
                             cwd=ROOT)
    assert ignored.returncode == 0


def test_no_workflow_publishes_to_pypi():
    for workflow in (ROOT / ".github/workflows").glob("*.yml"):
        assert "pypa/gh-action-pypi-publish" not in workflow.read_text(), workflow.name


def test_workflows_that_publish_pin_their_actions_by_commit():
    # These run with a token that can publish releases, the image or the site: a moved
    # or compromised tag of an action they use would run with it.
    for name in ("image.yml", "release-assets.yml", "pages.yml"):
        uses = re.findall(r"^\s*(?:-\s+)?uses:\s*(\S+)(.*)$", (ROOT / ".github/workflows" / name).read_text(), re.M)
        assert uses, name
        for action, rest in uses:
            assert re.fullmatch(r"[\w.-]+/[\w./-]+@[0-9a-f]{40}", action), f"{name}: {action}"
            assert re.fullmatch(r"\s+# v\d+(\.\d+)*", rest), f"{name}: {action} needs its version in a comment"
    assert "package-ecosystem: github-actions" in (ROOT / ".github/dependabot.yml").read_text()


def test_each_linux_release_image_is_smoke_tested_before_anything_is_attached():
    # CI tests only amd64 Linux and arm64 macOS; the arm64 Linux release must still start.
    workflow = (ROOT / ".github/workflows/release-assets.yml").read_text()
    linux = workflow.split("\n  linux:\n", 1)[1].split("\n  macos:\n", 1)[0]
    assert "runner: ubuntu-24.04-arm" in linux
    smoke = linux.split("- name: Smoke test the image on this architecture\n", 1)[1].split("\n      - name:", 1)[0]
    for check in ("curl -fsS http://127.0.0.1:8080/api/status", "python3 tools/smoke_trade.py http://127.0.0.1:8080",
                  "tools/contract_test.py http://127.0.0.1:8080"):
        assert check in smoke, check
    # The attach job has only the files a job keeps after its image passed.
    assert linux.index("Smoke test the image on this architecture") < linux.index("actions/upload-artifact@")
    assert "gh release upload" not in linux
    assert "if: always()" not in smoke


def test_release_script_attaches_only_its_own_archive_with_the_commit_revision():
    script = (ROOT / "tools/release.sh").read_text()
    # The workflow rebuilds and replaces the Linux archives, so a draft that carried
    # this script's copy would list a checksum for a file no longer on the release.
    assert 'package "$linux" "$dist/stage/prefix-linux" "$dist/linux"' in script
    assert '(cd "$dist" && sha *.tar.gz > SHA256SUMS)' in script
    assert '"$dist"/*.tar.gz "$dist/SHA256SUMS"' not in script
    assert 'gh release upload "v$version" --clobber "${assets[@]}"' in script
    # The image has no .git: it embeds the revision only if it is given one.
    assert 'docker build --build-arg OPENPORT_BUILD_REVISION="$revision"' in script
    assert '-DCMAKE_CXX_FLAGS="-ffile-prefix-map=$root=."' in script


def test_every_fetched_dependency_is_pinned_by_checksum():
    cmake = (ROOT / "cmake/Dependencies.cmake").read_text()
    blocks = re.findall(r"FetchContent_Declare\((\w+)(.*?)\)\n", cmake, re.S)
    names = [name for name, _ in blocks]
    assert {"databento", "nlohmann_json", "simdjson"} <= set(names)
    for name, block in blocks:
        assert re.search(r"\bURL_HASH SHA256=[0-9a-f]{64}\b", block), f"{name} has no checksum"
    # databento-cpp declares these itself by URL alone; the first declaration of a name
    # wins, so ours must come before its own is read.
    for name in ("json", "httplib", "date_src"):
        assert names.index(name) < names.index("databento"), name
