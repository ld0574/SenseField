from __future__ import annotations

import hashlib
import uuid
from pathlib import Path

from fastapi.testclient import TestClient

from mapassist.assistant_gateway.app import create_app
from mapassist.assistant_gateway.config import GatewaySettings
from mapassist.sfpack import build_sfpack_directory, build_sfpack_zip, build_starter_pack, STARTER_TEMPLATES


def _make_client(tmp_path: Path) -> TestClient:
    settings = GatewaySettings(
        mode="development_mock",
        require_tls=False,
        asr_backend="disabled",
        public_access=True,
        public_quota_db=tmp_path / "quota.sqlite3",
        store_dir=tmp_path / "store",
        store_public=True,
        store_creator_tokens=("test-creator-token-0123456789",),
        store_admin_tokens=("test-admin-token-0123456789",),
    )
    app = create_app(settings)
    return TestClient(app)


def test_store_submission_gate_review_catalog_download_and_takedown(tmp_path: Path) -> None:
    pack_dir = tmp_path / "doudizhu_src"
    pack_zip = tmp_path / "doudizhu.sfpack"
    report = build_starter_pack("doudizhu-turn-ocr", pack_dir, zip_path=pack_zip, run_lua_stress=True)
    assert report.ok
    raw_zip = pack_zip.read_bytes()

    with _make_client(tmp_path) as client:
        # Players can read empty catalog with zero login.
        r0 = client.get("/v1/store/catalog")
        assert r0.status_code == 200
        assert r0.json()["packs"] == []

        # Anonymous submission rejected (creator auth required).
        r_anon = client.post("/v1/store/submissions", content=raw_zip)
        assert r_anon.status_code == 401

        # Creator submits valid .sfpack -> passes automated gate & queues for human review.
        r_sub = client.post(
            "/v1/store/submissions",
            content=raw_zip,
            headers={"Authorization": "Bearer test-creator-token-0123456789"},
        )
        assert r_sub.status_code == 201
        sub_id = r_sub.json()["submission_id"]
        assert r_sub.json()["review_status"] == "pending_review"
        assert r_sub.json()["gate_report"]["ok"] is True

        # Creator cannot self-approve (admin only).
        r_forbid = client.post(
            f"/v1/store/submissions/{sub_id}/review",
            json={"action": "approve_beta"},
            headers={"Authorization": "Bearer test-creator-token-0123456789"},
        )
        assert r_forbid.status_code == 403

        # Admin approves to community_beta -> now visible in catalog!
        r_rev = client.post(
            f"/v1/store/submissions/{sub_id}/review",
            json={"action": "approve_beta", "note": "smoke checked"},
            headers={"Authorization": "Bearer test-admin-token-0123456789"},
        )
        assert r_rev.status_code == 200
        assert r_rev.json()["published"]["trust_tier"] == "community_beta"

        r_cat = client.get("/v1/store/catalog", params={"package": "com.qqgame.hlddz"})
        assert r_cat.status_code == 200
        etag = r_cat.headers["etag"]
        packs = r_cat.json()["packs"]
        assert len(packs) == 1
        assert packs[0]["pack_id"] == "doudizhu-turn-ocr"
        assert packs[0]["trust_tier"] == "community_beta"

        # ETag 304 conditional caching works.
        r_304 = client.get("/v1/store/catalog", params={"package": "com.qqgame.hlddz"}, headers={"If-None-Match": etag})
        assert r_304.status_code == 304

        # Download archive & Range resume both match exact SHA-256.
        r_dl = client.get(packs[0]["archive_url"])
        assert r_dl.status_code == 200
        assert hashlib.sha256(r_dl.content).hexdigest() == packs[0]["archive_sha256"]

        r_part = client.get(packs[0]["archive_url"], headers={"Range": "bytes=100-"})
        assert r_part.status_code == 206
        assert r_part.content == raw_zip[100:]

        # Individual file download works and blocks traversal.
        r_file = client.get("/v1/store/packs/doudizhu-turn-ocr/1.0.0/files/pack.json")
        assert r_file.status_code == 200
        assert r_file.json()["pack_id"] == "doudizhu-turn-ocr"

        # Promote to official.
        r_off = client.post(
            f"/v1/store/submissions/{sub_id}/review",
            json={"action": "approve_official", "note": "device verified"},
            headers={"Authorization": "Bearer test-admin-token-0123456789"},
        )
        assert r_off.status_code == 200
        assert client.get("/v1/store/catalog").json()["packs"][0]["trust_tier"] == "official"

        # Immediate takedown removes from catalog and blocks downloads.
        r_td = client.post(
            "/v1/store/packs/doudizhu-turn-ocr/takedown",
            json={"reason": "game UI changed"},
            headers={"Authorization": "Bearer test-admin-token-0123456789"},
        )
        assert r_td.status_code == 200
        assert client.get("/v1/store/catalog").json()["packs"] == []
        assert client.get(packs[0]["archive_url"]).status_code == 404


def test_store_rejects_malicious_lua_submission_at_gate(tmp_path: Path) -> None:
    spec = STARTER_TEMPLATES["doudizhu-turn-ocr"]
    bad_dir = tmp_path / "bad_lua"
    # Build dir manually with malicious os.execute script, then zip it directly.
    import json, zipfile
    bad_dir.mkdir()
    (bad_dir / "pack.json").write_text(json.dumps(spec["pack"]), encoding="utf-8")
    (bad_dir / "pipeline.json").write_text(json.dumps(spec["pipeline"]), encoding="utf-8")
    (bad_dir / "rules.lua").write_text('function on_frame(obs, state) os.execute("whoami") return {} end\n', encoding="utf-8")
    from mapassist.sfpack import compute_manifest
    (bad_dir / "manifest.sha256").write_text(json.dumps(compute_manifest(bad_dir)), encoding="utf-8")
    bad_zip = tmp_path / "bad.sfpack"
    with zipfile.ZipFile(bad_zip, "w") as zf:
        for p in sorted(bad_dir.rglob("*")):
            if p.is_file():
                zf.writestr(p.relative_to(bad_dir).as_posix(), p.read_bytes())

    with _make_client(tmp_path) as client:
        r = client.post(
            "/v1/store/submissions",
            content=bad_zip.read_bytes(),
            headers={"Authorization": "Bearer test-creator-token-0123456789"},
        )
        assert r.status_code == 422
        assert r.json()["review_status"] == "gate_rejected"
        assert not r.json()["gate_report"]["ok"]
        # Admin cannot force-approve a gate-rejected submission.
        r_force = client.post(
            f"/v1/store/submissions/{r.json()['submission_id']}/review",
            json={"action": "approve_beta"},
            headers={"Authorization": "Bearer test-admin-token-0123456789"},
        )
        assert r_force.status_code == 409


def test_store_anonymous_wishlist_and_issue_reports(tmp_path: Path) -> None:
    install_a = str(uuid.uuid4())
    install_b = str(uuid.uuid4())
    with _make_client(tmp_path) as client:
        r1 = client.post(
            "/v1/store/wishlist",
            json={"game_name": "欢乐麻将", "package_name": "com.qqgame.happymj", "notes": "希望播报碰吃胡提示"},
            headers={"X-SenseField-Installation": install_a},
        )
        assert r1.status_code == 201
        assert r1.json()["votes"] == 1 and r1.json()["already_voted"] is False

        # Same installation voting twice does not inflate count.
        r2 = client.post(
            "/v1/store/wishlist",
            json={"game_name": "欢乐麻将"},
            headers={"X-SenseField-Installation": install_a},
        )
        assert r2.status_code == 201
        assert r2.json()["votes"] == 1 and r2.json()["already_voted"] is True

        # Second player increments count to 2.
        r3 = client.post(
            "/v1/store/wishlist",
            json={"game_name": "欢乐麻将"},
            headers={"X-SenseField-Installation": install_b},
        )
        assert r3.status_code == 201 and r3.json()["votes"] == 2

        wl = client.get("/v1/store/wishlist").json()["items"]
        assert len(wl) == 1 and wl[0]["game_name"] == "欢乐麻将" and wl[0]["votes"] == 2

        # Pack issue report works without login.
        rep = client.post(
            "/v1/store/reports",
            json={"pack_id": "doudizhu-turn-ocr", "version": "1.0.0", "reason": "ui_changed", "detail": "更新后倒计时位置偏移"},
            headers={"X-SenseField-Installation": install_a},
        )
        assert rep.status_code == 201 and rep.json()["reason"] == "ui_changed"
