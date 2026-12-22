from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import sys

import pytest

from mapassist.assistant_gateway import cli
from mapassist.assistant_gateway.config import GatewaySettings


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("assistant_direct_start", ROOT / "deploy/assistant/start.py")
start = importlib.util.module_from_spec(spec)
spec.loader.exec_module(start)


@pytest.fixture
def clean_environment(monkeypatch):
    # start.main writes settings directly; discard every added key at teardown.
    monkeypatch.setattr(os, "environ", os.environ.copy())
    for key in list(os.environ):
        if key.startswith("ASSISTANT_GATEWAY_") or key == "ZHIPU_API_KEY":
            monkeypatch.delenv(key)
    monkeypatch.setattr(sys, "argv", ["start.py"])
    monkeypatch.setattr(sys, "path", list(sys.path))


def old_configuration(tmp_path):
    config = {
        "ASSISTANT_GATEWAY_VISION_PROVIDER": "compatible",
        "ASSISTANT_GATEWAY_VISION_BASE_URL": "https://vision.example.invalid/v1",
        "ASSISTANT_GATEWAY_VISION_MODEL": "qwen/qwen3.8-27b",
        "ASSISTANT_GATEWAY_VISION_API_KEY": "test-preserved-provider-key",
        "ASSISTANT_GATEWAY_DEVICE_TOKENS": "test-existing-device-code",
        "ASSISTANT_GATEWAY_TLS_CERT": "/deleted/backend.crt",
        "ASSISTANT_GATEWAY_TLS_KEY": "/deleted/backend.key",
        "ASSISTANT_GATEWAY_HOST": "0.0.0.0",
        "ASSISTANT_GATEWAY_ASR_BACKEND": "paraformer_streaming",
    }
    path = tmp_path / "gateway.json"
    path.write_text(json.dumps(config, indent=3))
    path.chmod(0o400)
    return path, config


def test_direct_start_uses_original_credentials_and_only_process_local_transport_overrides(
        tmp_path, monkeypatch, clean_environment):
    path, original = old_configuration(tmp_path)
    before = path.read_bytes()
    captured = {}
    def serve():
        settings = GatewaySettings.from_env(require_tls=False, local_tls_proxy=True)
        settings.validate_production()
        captured.update(settings=settings, argv=list(sys.argv), env=dict(os.environ))
    monkeypatch.setattr(cli, "main", serve)
    start.main(["--foreground", "--config", str(path), "--port", "18765"])
    assert captured["settings"].vision_api_key == original["ASSISTANT_GATEWAY_VISION_API_KEY"]
    assert captured["settings"].device_tokens == (original["ASSISTANT_GATEWAY_DEVICE_TOKENS"],)
    assert captured["settings"].asr_backend == "disabled"
    assert captured["env"]["ASSISTANT_GATEWAY_HOST"] == "127.0.0.1"
    assert "ASSISTANT_GATEWAY_TLS_CERT" not in captured["env"]
    assert "ASSISTANT_GATEWAY_TLS_KEY" not in captured["env"]
    assert captured["argv"][-2:] == ["--port", "18765"]
    assert path.read_bytes() == before
    assert list(tmp_path.iterdir()) == [path]


@pytest.mark.parametrize("args", [["--port", "0"], ["--port", "65536"], ["--host", "0.0.0.0"]])
def test_direct_start_cannot_expose_plaintext_on_an_external_interface(args, clean_environment):
    with pytest.raises(SystemExit) as error:
        start.main(args)
    assert error.value.code == 2


@pytest.mark.parametrize("public_access, model_override, expected", [
    ("1", None, True), ("0", None, False), ("1", "0", False), ("0", "1", True),
])
def test_bundled_models_start_without_editing_private_configuration(
        tmp_path, monkeypatch, clean_environment, public_access, model_override, expected):
    import hashlib
    import shutil

    app = tmp_path / "app"
    deploy = app / "deploy/assistant"
    deploy.mkdir(parents=True)
    shutil.copy2(ROOT / "deploy/assistant/install-game-models.py", deploy / "install-game-models.py")
    models = app / "game-models"
    payload = models / "hok/v1/model.bin"
    payload.parent.mkdir(parents=True)
    payload.write_bytes(b"model")
    index = {"schema": 1, "packs": {"hok": {"version": "v1", "files": [
        {"name": "model.bin", "bytes": 5, "sha256": hashlib.sha256(b"model").hexdigest()},
    ]}}}
    (models / "bundle-index.json").write_text(json.dumps(index))
    path, values = old_configuration(tmp_path)
    values["ASSISTANT_GATEWAY_PUBLIC_ACCESS"] = public_access
    if model_override is not None:
        values["ASSISTANT_GATEWAY_GAME_MODELS_PUBLIC"] = model_override
    path.chmod(0o600)
    path.write_text(json.dumps(values))
    path.chmod(0o400)
    original = path.read_bytes()
    monkeypatch.setattr(start, "ROOT", app)
    monkeypatch.setattr(start, "DEPLOY_DIR", deploy)
    monkeypatch.setattr(start, "RUNTIME_DIR", deploy / "runtime")
    shutil.copy2(ROOT / "deploy/assistant/serve.py", deploy / "serve.py")
    captured = {}
    monkeypatch.setattr(cli, "main", lambda: captured.update(
        settings=GatewaySettings.from_env(require_tls=False, local_tls_proxy=True)))

    start.main(["--foreground", "--config", str(path)])

    assert captured["settings"].game_models_dir == models.resolve()
    assert captured["settings"].game_models_public is expected
    assert captured["settings"].vision_api_key == values["ASSISTANT_GATEWAY_VISION_API_KEY"]
    assert (models / "game-models.json").is_file()
    assert path.read_bytes() == original


@pytest.mark.parametrize("condition", ["missing", "readable_by_others", "invalid"])
def test_invalid_private_configuration_fails_without_starting_or_echoing_its_contents(
        tmp_path, monkeypatch, clean_environment, capsys, condition):
    path, original = old_configuration(tmp_path)
    if condition == "missing":
        path.unlink()
    elif condition == "readable_by_others":
        path.chmod(0o644)
    else:
        path.chmod(0o600)
        path.write_text('{"private-test-value":')
        path.chmod(0o400)
    monkeypatch.setattr(cli, "main", lambda: pytest.fail("Must not start with invalid configuration"))
    with pytest.raises(SystemExit) as error:
        start.main(["--foreground", "--config", str(path)])
    assert error.value.code == 2
    output = capsys.readouterr()
    assert original["ASSISTANT_GATEWAY_VISION_API_KEY"] not in output.err
    assert original["ASSISTANT_GATEWAY_DEVICE_TOKENS"] not in output.err


@pytest.fixture
def isolated_launcher(tmp_path, clean_environment):
    import shutil
    import subprocess

    app = tmp_path / "server with spaces"
    deploy = app / "deploy/assistant"
    deploy.mkdir(parents=True)
    for filename in ("start.sh", "start.py", "serve.py"):
        shutil.copy2(ROOT / "deploy/assistant" / filename, deploy / filename)
    (app / ".venv").symlink_to(ROOT / ".venv", target_is_directory=True)
    (app / "python").symlink_to(ROOT / "python", target_is_directory=True)

    def command(*argv):
        return subprocess.run(["bash", str(deploy / "start.sh"), *argv], cwd=tmp_path,
                              env=os.environ.copy(), capture_output=True, text=True, timeout=20)

    yield deploy, command
    command("stop")


def free_port():
    import socket
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def test_default_start_detaches_and_manages_a_single_real_server(tmp_path, isolated_launcher):
    import stat
    import urllib.request

    deploy, command = isolated_launcher
    path, _ = old_configuration(tmp_path)
    before = path.read_bytes()
    port = free_port()
    argv = ("--config", str(path), "--port", str(port))
    result = command(*argv)
    assert result.returncode == 0, result.stderr
    pid_file = deploy / "runtime/assistant.pid"
    pid = json.loads(pid_file.read_text())["pid"]
    assert os.getsid(pid) == pid  # Separate session, with no controlling terminal.
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(f"http://127.0.0.1:{port}/health", timeout=2) as response:
        assert json.load(response)["status"] == "vision_only"
    with opener.open(f"http://127.0.0.1:{port}/v1/store/catalog", timeout=2) as response:
        catalog = json.load(response)
        assert catalog["schema_version"] == 1
        assert isinstance(catalog["packs"], list)
    assert command("status").returncode == 0
    assert str(pid) in command("status").stdout
    assert command(*argv).returncode == 0
    assert json.loads(pid_file.read_text())["pid"] == pid
    assert command("logs").returncode == 0
    assert command("restart", *argv).returncode == 0
    new_pid = json.loads(pid_file.read_text())["pid"]
    assert new_pid != pid
    assert path.read_bytes() == before
    assert stat.S_IMODE(pid_file.stat().st_mode) == 0o600
    assert stat.S_IMODE((deploy / "runtime/assistant.log").stat().st_mode) == 0o600
    assert not any((deploy.parents[1] / name).exists() for name in ("assistant.pid", "assistant.log"))
    assert command("stop").returncode == 0
    assert not pid_file.exists()
    assert "未运行" in command("status").stdout
    assert command("stop").returncode == 0


def test_background_start_reports_invalid_config_without_leaving_a_process(tmp_path, isolated_launcher):
    deploy, command = isolated_launcher
    path, original = old_configuration(tmp_path)
    path.chmod(0o644)
    result = command("--config", str(path), "--port", str(free_port()))
    assert result.returncode == 1
    assert "启动失败" in result.stderr
    assert not (deploy / "runtime/assistant.pid").exists()
    assert "未运行" in command("status").stdout
    log = command("logs")
    combined = result.stdout + result.stderr + log.stdout + log.stderr
    assert original["ASSISTANT_GATEWAY_VISION_API_KEY"] not in combined
    assert original["ASSISTANT_GATEWAY_DEVICE_TOKENS"] not in combined


def test_background_start_rejects_another_listener(tmp_path, isolated_launcher):
    import socket

    deploy, command = isolated_launcher
    path, _ = old_configuration(tmp_path)
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        result = command("--config", str(path), "--port", str(listener.getsockname()[1]))
    assert result.returncode == 1
    assert "已被其他进程占用" in result.stderr
    assert not (deploy / "runtime/assistant.pid").exists()


def test_stale_pid_record_never_signals_an_unrelated_process(isolated_launcher):
    deploy, command = isolated_launcher
    runtime = deploy / "runtime"
    runtime.mkdir()
    (runtime / "assistant.pid").write_text(json.dumps({
        "pid": os.getpid(), "signature": start.process_signature(os.getpid()),
    }))
    result = command("stop")
    assert result.returncode == 0
    assert "未运行" in result.stdout
    assert not (runtime / "assistant.pid").exists()
    os.kill(os.getpid(), 0)
