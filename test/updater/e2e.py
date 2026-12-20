"""Exercise the CLI, download, handoff and installed client using only loopback HTTPS."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import time
from urllib.parse import parse_qs, urlsplit
import zipfile

from https_server import Handler, fixture


class ProjectServer(Handler):
    def do_GET(self):
        """Record the exact source and version chosen by the real CLI."""
        server = self.server
        scenario = server.scenario
        status = 200
        request = urlsplit(self.path)
        params = parse_qs(request.query)
        url = f"https://127.0.0.1:{server.server_port}/asset"
        if request.path == "/api/resources/Demo/latest":
            assert "current_version" not in params
            server.platform = params["os"][0] + "-" + params["arch"][0]
            data = {"version_name": "v2.0.0"}
            if "cdk" in params:
                server.calls.append("authorize")
                assert params["cdk"] == ["test-only"]
                data.update(url=url, filesize=server.size, sha256=server.digest, update_type="full",
                            cdk_expired_time=int(time.time()) + 30 * 86400 + 3600)
            else:
                server.calls.append("check")
            response = dict(code=0, data=data)
            if "cdk" in params:
                if scenario in ("quota", "both-fail"):
                    status = 403
                    response = dict(code=7003, msg="https://redacted.invalid/?cdk=test-only")
                elif scenario == "expired":
                    data["cdk_expired_time"] = int(time.time()) - 1
                elif scenario == "unknown":
                    del data["cdk_expired_time"]
                elif scenario == "missing-hash":
                    del data["sha256"]
                elif scenario == "mismatch":
                    data["sha256"] = "0" * 64
                    data["filesize"] = 3
                elif scenario == "changed":
                    data["version_name"] = "v3.0.0"
            elif scenario == "discovery-failure":
                status = 404
                response = dict(code=8001, msg="sensitive")
        elif request.path == "/repos/demo/project/releases/latest":
            server.calls.append("latest")
            response = dict(tag_name="v2.0.0", draft=False)
        elif request.path == "/repos/demo/project/releases/tags/v2.0.0":
            server.calls.append("pin")
            asset = dict(name=f"Demo-{server.platform}-v2.0.0-PiCLI{server.extension}",
                         browser_download_url=url, digest="sha256:" + server.digest, size=server.size)
            response = dict(tag_name="v2.0.0", draft=False, assets=[asset])
            if scenario in ("both-fail", "missing-asset", "transport", "changed"):
                response["assets"] = []
        elif request.path == "/asset":
            server.calls.append("download")
            if scenario == "transport":
                self.send_error(503)
                return
            if scenario == "mismatch":
                self.send_response(200)
                self.send_header("Content-Length", "3")
                self.end_headers()
                self.wfile.write(b"bad")
                return
            self.send_response(200)
            self.send_header("Content-Length", str(server.size))
            self.end_headers()
            with server.package.open("rb") as stream:
                shutil.copyfileobj(stream, self.wfile)
            return
        else:
            server.calls.append("unexpected")
            self.send_error(404)
            return
        body = json.dumps(response).encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def package(server, candidate):
    """Ship one outer directory with the actual runtime, renamed entry and helper."""
    server.extension = ".zip" if os.name == "nt" else ".tar.gz"
    server.package = candidate.parent / ("release" + server.extension)
    if os.name == "nt":
        with zipfile.ZipFile(server.package, "w") as archive:
            for item in candidate.rglob("*"):
                if item.is_file():
                    archive.write(item, Path("release") / item.relative_to(candidate))
    else:
        with tarfile.open(server.package, "w:gz", compresslevel=1) as archive:
            archive.add(candidate, arcname="release")
    server.size = server.package.stat().st_size
    digest = hashlib.sha256()
    with server.package.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    server.digest = digest.hexdigest()


def check_cdk(server, executable, run):
    """Confirm quota consent, a single authorization and no download or startup request."""
    options = {key: value for key, value in run.items() if key != "stdin"}
    for args in ([], ["--yes"]):
        missing = subprocess.run([executable, "--check-cdk", *args], **run)
        assert missing.returncode == 1 and not server.calls
        assert b"No MirrorChyan CDK" in missing.stderr and b"Continue?" not in missing.stdout
    if os.name == "posix":
        # Give the hidden prompt a real terminal, with no saved or inherited key.
        master, terminal = os.openpty()
        try:
            os.write(master, b"y\ntest-only\n")
            result = subprocess.run([executable, "--check-cdk"], stdin=terminal, **options)
            assert result.returncode == 0 and server.calls == ["authorize"]
            assert b"this query only" in result.stdout and b"test-only" not in result.stdout + result.stderr
        finally:
            os.close(terminal)
            os.close(master)
        server.calls.clear()
        missing = subprocess.run([executable, "--check-cdk", "--yes"], **run)
        assert missing.returncode == 1 and not server.calls
    options["env"] = dict(run["env"], MAAPICLI_MIRRORCHYAN_CDK="test-only")
    for args, reply, expected in [([], b"n\n", 1), ([], b"y\n", 0), (["--yes"], b"", 0)]:
        server.calls.clear()
        result = subprocess.run([executable, "--check-cdk", *args], input=reply, **options)
        output = result.stdout + result.stderr
        assert result.returncode == expected and b"test-only" not in output, output
        assert (b"quota" in output) == (not args)
        assert server.calls == ([] if expected else ["authorize"]), server.calls
        if not expected:
            assert b"Remaining: 30 days" in output and b"Expiration: " in output
    server.calls.clear()


def check_failures(server, executable, run):
    """Assert exact request counts, redaction, version pinning and terminal integrity failures."""
    keyed = dict(run, env=dict(run["env"], MAAPICLI_MIRRORCHYAN_CDK="test-only"))
    for scenario, command, use_key, expected, calls, hint in [
        ("discovery-failure", "--check-update", True, 0, ["check", "latest"], b"8001"),
        ("expired", "--check-cdk --yes", True, 1, ["authorize"], b"Expired"),
        ("unknown", "--check-cdk --yes", True, 0, ["authorize"], b"Unknown"),
        ("quota", "--check-cdk --yes", True, 1, ["authorize"], b"7003"),
        ("quota", "--update --yes --source mirrorchyan", True, 1, ["check", "authorize"], b"7003"),
        ("missing-asset", "--update --yes --source github", True, 1, ["check", "pin"], b"No matching"),
        ("missing-asset", "--update --yes", False, 1, ["check", "pin"], b"No matching"),
        ("missing-hash", "--update --yes", True, 1, ["check", "authorize"], b"No trustworthy"),
        ("mismatch", "--update --yes", True, 1, ["check", "authorize", "download"], b"mismatch"),
        ("changed", "--update --yes", True, 1, ["check", "authorize", "pin"], b"v2.0.0"),
        ("both-fail", "--update --yes", True, 1, ["check", "authorize", "pin"], b"7003"),
        ("transport", "--update --yes", True, 1, ["check", "authorize"] + ["download"] * 3 + ["pin"], b"switching"),
    ]:
        server.calls.clear()
        server.scenario = scenario
        result = subprocess.run([executable, *command.split()], **(keyed if use_key else run))
        output = result.stdout + result.stderr
        assert b"test-only" not in output and b"redacted.invalid" not in output and b"sensitive" not in output
        assert result.returncode == expected and hint in output, (scenario, result.returncode, output[-1000:])
        assert server.calls == calls, (scenario, server.calls)
        assert b"CDK (hidden" not in output
    server.calls.clear()
    server.scenario = "normal"


def check_session(server, executable, run):
    """Drive the update menu through a POSIX terminal and verify the key dies with the process."""
    config = executable.parent / "config/maa_pi_config.json"
    config.write_text(json.dumps(dict(controller=dict(name="first-controller"), resource="default-resource",
                                      task=[dict(name="main-task")])))
    master, terminal = os.openpty()
    try:
        os.write(master, b"8\n4\n1\ntest-only\n8\n9\n")
        result = subprocess.run([executable, "--no-update-check"], **dict(run, stdin=terminal))
        output = result.stdout + result.stderr
        assert result.returncode == 0 and b"MirrorChyan CDK: Session only" in output, output[-1000:]
        assert server.calls == ["check"] and b"test-only" not in output
        assert b"test-only" not in config.read_bytes()
    finally:
        os.close(terminal)
        os.close(master)
    server.calls.clear()
    result = subprocess.run([executable, "--check-cdk", "--yes"], **run)
    assert result.returncode == 1 and not server.calls


def exercise(server, folder, client, helper, runtime, broken, fallback=False):
    """Check both a successful GitHub install and rollback after an authorized mirror download."""
    server.scenario = "quota" if fallback else "normal"
    parent = folder / ("rollback" if broken else "fallback" if fallback else "success")
    root = parent / "Example 项目"
    root.mkdir(parents=True)
    entry = "Demo" + client.suffix
    for item in runtime.iterdir():
        if item.is_file() and (item.suffix.lower() == ".dll" or ".so" in item.name):
            shutil.copy2(item, root / item.name)
    shutil.copy2(client, root / entry)
    shutil.copy2(helper, root / helper.name)
    fixture_path = Path(__file__).resolve().parents[1] / "cli/fixtures/eof/interface.json"
    pi = json.loads(fixture_path.read_text(encoding="utf-8"))
    pi.update(name="fixture", version="v1.0.0", mirrorchyan_rid="Demo",
              mirrorchyan_multiplatform=True, github="https://github.com/demo/project")
    (root / "interface.json").write_text(json.dumps(pi))
    candidate = parent / "new"
    shutil.copytree(root, candidate)
    (candidate / "interface.json").write_text(json.dumps(dict(pi, version="v2.0.0")))
    (candidate / "config").mkdir()
    (candidate / "config/user.ini").write_text("default")
    (candidate / "config/new.ini").write_text("new")
    if not broken:
        (candidate / "resource").mkdir()
        (candidate / "resource/current.txt").write_text("new")
    package(server, candidate)
    for name in ["config/user.ini", "debug/old.log", "resource/obsolete.txt", "notes.txt"]:
        (root / name).parent.mkdir(exist_ok=True)
        (root / name).write_text("original")
    env = dict(os.environ, MAAPICLI_TEST_CA=str(folder / "test.pem"), MAAPICLI_TEST_PORT=str(server.server_port),
               LOCALAPPDATA=str(parent / "profile"), XDG_CONFIG_HOME=str(parent / "profile"))
    for key in ["MAAPICLI_MIRRORCHYAN_CDK", "LD_LIBRARY_PATH", "LD_PRELOAD"]:
        env.pop(key, None)
    if os.name == "nt":
        system = os.environ["SystemRoot"]
        env["PATH"] = os.pathsep.join([str(Path(system) / "System32"), system])
    if broken or fallback:
        env["MAAPICLI_MIRRORCHYAN_CDK"] = "test-only"
    server.calls.clear()
    run = dict(cwd=parent, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
    if not broken and not fallback:
        check_cdk(server, root / entry, run)
        subprocess.run([root / entry, "-d"], **run)
        assert not server.calls, server.calls
        assert not (root / "config/maa_pi_update.json").exists()
        check_failures(server, root / entry, run)
        if os.name == "posix":
            check_session(server, root / entry, run)
    if fallback:
        options = {key: value for key, value in run.items() if key != "stdin"}
        result = subprocess.run([root / entry, "--update"], input=b"y\n", **options)
    else:
        result = subprocess.run([root / entry, "--update", "--yes"], **run)
    output = result.stdout + result.stderr
    assert b"test-only" not in output
    assert (b"Remaining: 30 days" in output) == broken, output[-1000:]
    assert result.returncode == 10, (result.returncode, output[-1000:])
    if fallback:
        assert server.calls == ["check", "authorize", "pin", "download"], server.calls
        assert b"Automatically switching to GitHub for v2.0.0" in output
    else:
        assert server.calls == ["check", "authorize" if broken else "pin", "download"], server.calls
    work = next((parent / ".maapicli-update").iterdir())
    state = work / "state.json"
    token = json.loads(state.read_bytes())["transaction"]
    result = subprocess.run([work / helper.name, "--wait", token], **run)
    phase = json.loads(state.read_bytes())["phase"]
    assert result.returncode == int(broken) and phase == ("rolled_back" if broken else "completed"), (phase, output[-1000:])
    assert json.loads((root / "interface.json").read_bytes())["version"] == ("v1.0.0" if broken else "v2.0.0")
    assert (root / "config/user.ini").read_text() == (root / "debug/old.log").read_text() == "original"
    assert (root / "resource/obsolete.txt").exists() == broken
    assert (root / "config/new.ini").exists() != broken
    assert all(b"test-only" not in file.read_bytes() for file in [state, work / "update.log"])
    if not broken:
        preferences = (root / "config/maa_pi_update.json").read_bytes()
        assert json.loads(preferences)["download_source"] == "auto" and b"test-only" not in preferences
        assert (next((work / "backup").iterdir()) / "notes.txt").read_text() == "original"
        assert not (root / "notes.txt").exists()
        server.calls.clear()
        result = subprocess.run([root / entry, "--check-update"], **run)
        assert result.returncode == 0 and server.calls == ["check"], server.calls


if __name__ == "__main__":
    with fixture(sys.argv[1], ProjectServer) as (server, folder):
        for broken, fallback in [(False, False), (True, False), (False, True)]:
            exercise(server, folder, *map(Path, sys.argv[2:]), broken, fallback)
