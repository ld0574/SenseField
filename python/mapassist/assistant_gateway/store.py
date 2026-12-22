"""Capability Store, automated submission gate, three-tier review, and wishlist API."""

from __future__ import annotations

import asyncio
import hashlib
import json
import re
import secrets
import shutil
import sqlite3
import tempfile
import time
import zipfile
from pathlib import Path
from typing import Any

from fastapi import Request
from fastapi.responses import JSONResponse, Response, StreamingResponse

from ..sfpack.schema import (
    MAX_PACK_TOTAL_BYTES,
    PACK_ID_RE,
    VERSION_RE,
    find_forbidden_wording,
    is_safe_pack_relpath,
    verify_sfpack_archive,
)
from .errors import GatewayError
from .public_access import PublicQuotaExceeded, installation_key

_SUBMISSION_ID_RE = re.compile(r"^[0-9a-f]{16,32}$")
_VALID_REPORT_REASONS = frozenset({"ui_changed", "false_alert", "missing_alert", "audio_issue", "policy_violation", "other"})


class CapabilityStoreRepository:
    """Single-node SQLite + filesystem store for verified .sfpack capability packs."""

    def __init__(self, root: Path):
        self.root = root.resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        self.published_dir = self.root / "published"
        self.submissions_dir = self.root / "submissions"
        self.published_dir.mkdir(parents=True, exist_ok=True)
        self.submissions_dir.mkdir(parents=True, exist_ok=True)
        self.db_path = self.root / "store.sqlite3"
        self._init_db()

    def _connect(self) -> sqlite3.Connection:
        conn = sqlite3.connect(self.db_path, timeout=5)
        conn.row_factory = sqlite3.Row
        return conn

    def _init_db(self) -> None:
        with self._connect() as db:
            db.execute("""
                CREATE TABLE IF NOT EXISTS packs (
                    pack_id TEXT NOT NULL,
                    version TEXT NOT NULL,
                    trust_tier TEXT NOT NULL,
                    status TEXT NOT NULL,
                    name TEXT NOT NULL,
                    game_name TEXT NOT NULL,
                    target_packages_json TEXT NOT NULL,
                    orientation TEXT NOT NULL,
                    summary TEXT NOT NULL,
                    author TEXT NOT NULL,
                    min_engine_version INTEGER NOT NULL,
                    primitives_json TEXT NOT NULL,
                    permissions_json TEXT NOT NULL,
                    sample_cues_json TEXT NOT NULL,
                    total_bytes INTEGER NOT NULL,
                    archive_bytes INTEGER NOT NULL,
                    archive_sha256 TEXT NOT NULL,
                    published_at INTEGER NOT NULL,
                    takedown_reason TEXT,
                    PRIMARY KEY (pack_id, version)
                )
            """)
            db.execute("""
                CREATE TABLE IF NOT EXISTS submissions (
                    submission_id TEXT PRIMARY KEY,
                    submitter_id TEXT NOT NULL,
                    pack_id TEXT,
                    version TEXT,
                    archive_path TEXT NOT NULL,
                    archive_sha256 TEXT NOT NULL,
                    gate_ok INTEGER NOT NULL,
                    gate_report_json TEXT NOT NULL,
                    review_status TEXT NOT NULL,
                    review_note TEXT,
                    created_at INTEGER NOT NULL,
                    reviewed_at INTEGER
                )
            """)
            db.execute("""
                CREATE TABLE IF NOT EXISTS wishlist (
                    game_name TEXT PRIMARY KEY,
                    package_name TEXT NOT NULL,
                    notes TEXT NOT NULL,
                    votes INTEGER NOT NULL,
                    updated_at INTEGER NOT NULL
                )
            """)
            db.execute("""
                CREATE TABLE IF NOT EXISTS wishlist_votes (
                    game_name TEXT NOT NULL,
                    voter_hash TEXT NOT NULL,
                    created_at INTEGER NOT NULL,
                    PRIMARY KEY (game_name, voter_hash)
                )
            """)
            db.execute("""
                CREATE TABLE IF NOT EXISTS pack_reports (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    pack_id TEXT NOT NULL,
                    version TEXT NOT NULL,
                    reason TEXT NOT NULL,
                    detail TEXT NOT NULL,
                    reporter_hash TEXT NOT NULL,
                    created_at INTEGER NOT NULL
                )
            """)

    def publish_archive(self, archive_path: Path, *, trust_tier: str, run_lua_stress: bool = True) -> dict[str, Any]:
        if trust_tier not in {"community_beta", "official"}:
            raise ValueError("Published packs must be community_beta or official")
        report = verify_sfpack_archive(archive_path, run_lua_stress=run_lua_stress)
        if not report.ok or not report.pack_id or not report.version:
            raise ValueError("; ".join(report.errors) or "Invalid .sfpack archive")

        with zipfile.ZipFile(archive_path, "r") as zf:
            pack_meta = json.loads(zf.read("pack.json").decode("utf-8"))
            files = [info for info in zf.infolist() if not info.is_dir()]
            target_dir = self.published_dir / report.pack_id / report.version
            stage_dir = self.published_dir / report.pack_id / f"{report.version}.staging-{secrets.token_hex(4)}"
            stage_dir.mkdir(parents=True, exist_ok=True)
            try:
                for info in files:
                    if not is_safe_pack_relpath(info.filename):
                        raise ValueError(f"Unsafe path: {info.filename}")
                    dest = stage_dir / info.filename
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes(zf.read(info.filename))
                # Store verified archive alongside extracted files.
                raw_archive = archive_path.read_bytes()
                archive_sha = hashlib.sha256(raw_archive).hexdigest()
                (stage_dir / ".pack.sfpack").write_bytes(raw_archive)
                if target_dir.exists():
                    shutil.rmtree(target_dir)
                stage_dir.rename(target_dir)
            except Exception:
                shutil.rmtree(stage_dir, ignore_errors=True)
                raise

        now = int(time.time())
        with self._connect() as db:
            db.execute("""
                INSERT INTO packs (
                    pack_id, version, trust_tier, status, name, game_name,
                    target_packages_json, orientation, summary, author,
                    min_engine_version, primitives_json, permissions_json,
                    sample_cues_json, total_bytes, archive_bytes, archive_sha256,
                    published_at, takedown_reason
                ) VALUES (?, ?, ?, 'active', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, NULL)
                ON CONFLICT(pack_id, version) DO UPDATE SET
                    trust_tier=excluded.trust_tier,
                    status='active',
                    name=excluded.name,
                    game_name=excluded.game_name,
                    target_packages_json=excluded.target_packages_json,
                    orientation=excluded.orientation,
                    summary=excluded.summary,
                    author=excluded.author,
                    min_engine_version=excluded.min_engine_version,
                    primitives_json=excluded.primitives_json,
                    permissions_json=excluded.permissions_json,
                    sample_cues_json=excluded.sample_cues_json,
                    total_bytes=excluded.total_bytes,
                    archive_bytes=excluded.archive_bytes,
                    archive_sha256=excluded.archive_sha256,
                    published_at=excluded.published_at,
                    takedown_reason=NULL
            """, (
                report.pack_id,
                report.version,
                trust_tier,
                pack_meta["name"],
                pack_meta["game_name"],
                json.dumps(pack_meta["target_packages"], ensure_ascii=False),
                pack_meta["orientation"],
                pack_meta["summary"],
                pack_meta["author"],
                pack_meta["min_engine_version"],
                json.dumps(pack_meta["primitives"], ensure_ascii=False),
                json.dumps(pack_meta["permissions"], ensure_ascii=False),
                json.dumps(pack_meta.get("sample_cues", []), ensure_ascii=False),
                report.total_bytes,
                len(raw_archive),
                archive_sha,
                now,
            ))
        return {
            "pack_id": report.pack_id,
            "version": report.version,
            "trust_tier": trust_tier,
            "archive_sha256": archive_sha,
            "archive_bytes": len(raw_archive),
        }

    def list_catalog(self, *, package_filter: str | None = None, tier_filter: str | None = None) -> list[dict[str, Any]]:
        with self._connect() as db:
            rows = db.execute("""
                SELECT * FROM packs
                WHERE status = 'active'
                ORDER BY
                    CASE trust_tier WHEN 'official' THEN 0 ELSE 1 END,
                    published_at DESC,
                    pack_id ASC
            """).fetchall()
        items: list[dict[str, Any]] = []
        for row in rows:
            if tier_filter and row["trust_tier"] != tier_filter:
                continue
            target_packages = json.loads(row["target_packages_json"])
            if package_filter and package_filter not in target_packages:
                continue
            items.append({
                "pack_id": row["pack_id"],
                "version": row["version"],
                "trust_tier": row["trust_tier"],
                "name": row["name"],
                "game_name": row["game_name"],
                "target_packages": target_packages,
                "orientation": row["orientation"],
                "summary": row["summary"],
                "author": row["author"],
                "min_engine_version": row["min_engine_version"],
                "primitives": json.loads(row["primitives_json"]),
                "permissions": json.loads(row["permissions_json"]),
                "sample_cues": json.loads(row["sample_cues_json"]),
                "total_bytes": row["total_bytes"],
                "archive_bytes": row["archive_bytes"],
                "archive_sha256": row["archive_sha256"],
                "published_at": row["published_at"],
                "archive_url": f"/v1/store/packs/{row['pack_id']}/{row['version']}/archive",
            })
        return items

    def get_active_pack_file(self, pack_id: str, version: str, rel_path: str | None = None) -> tuple[Path, str]:
        if not PACK_ID_RE.fullmatch(pack_id) or not VERSION_RE.fullmatch(version):
            raise GatewayError("invalid_pack_ref", "能力包标识无效。", http_status=400)
        with self._connect() as db:
            row = db.execute(
                "SELECT status, archive_sha256 FROM packs WHERE pack_id = ? AND version = ?",
                (pack_id, version),
            ).fetchone()
        if row is None or row["status"] != "active":
            raise GatewayError("pack_unavailable", "该能力包不存在或已下架。", http_status=404)
        pack_root = (self.published_dir / pack_id / version).resolve()
        if rel_path is None:
            archive = pack_root / ".pack.sfpack"
            if not archive.is_file():
                raise GatewayError("pack_file_missing", "能力包归档缺失。", http_status=404)
            return archive, row["archive_sha256"]
        if not is_safe_pack_relpath(rel_path):
            raise GatewayError("invalid_pack_file", "文件路径无效。", http_status=400)
        target = (pack_root / rel_path).resolve()
        if not target.is_relative_to(pack_root) or not target.is_file() or target.is_symlink():
            raise GatewayError("pack_file_missing", "能力包文件不存在。", http_status=404)
        digest = hashlib.sha256(target.read_bytes()).hexdigest()
        return target, digest

    def create_submission(self, raw_zip: bytes, submitter_id: str, *, run_lua_stress: bool = True) -> dict[str, Any]:
        if not raw_zip or len(raw_zip) > MAX_PACK_TOTAL_BYTES:
            raise GatewayError("submission_size_invalid", "能力包大小超出限制。", http_status=413)
        sub_id = secrets.token_hex(12)
        archive_sha = hashlib.sha256(raw_zip).hexdigest()
        dest = self.submissions_dir / f"{sub_id}.sfpack"
        with tempfile.NamedTemporaryFile(dir=self.submissions_dir, prefix=".sub-", delete=False) as tmp:
            tmp_path = Path(tmp.name)
            tmp.write(raw_zip)
        tmp_path.replace(dest)

        report = verify_sfpack_archive(dest, run_lua_stress=run_lua_stress)
        gate_report = {
            "ok": report.ok,
            "pack_id": report.pack_id,
            "version": report.version,
            "file_count": report.file_count,
            "total_bytes": report.total_bytes,
            "errors": list(report.errors),
            "warnings": list(report.warnings),
        }
        review_status = "pending_review" if report.ok else "gate_rejected"
        now = int(time.time())
        with self._connect() as db:
            db.execute("""
                INSERT INTO submissions (
                    submission_id, submitter_id, pack_id, version, archive_path,
                    archive_sha256, gate_ok, gate_report_json, review_status,
                    review_note, created_at, reviewed_at
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, NULL, ?, NULL)
            """, (
                sub_id,
                submitter_id,
                report.pack_id,
                report.version,
                str(dest.name),
                archive_sha,
                1 if report.ok else 0,
                json.dumps(gate_report, ensure_ascii=False),
                review_status,
                now,
            ))
        return {
            "submission_id": sub_id,
            "review_status": review_status,
            "gate_report": gate_report,
            "archive_sha256": archive_sha,
        }

    def review_submission(self, submission_id: str, *, action: str, note: str = "") -> dict[str, Any]:
        if not _SUBMISSION_ID_RE.fullmatch(submission_id):
            raise GatewayError("invalid_submission_id", "投稿编号无效。", http_status=400)
        if action not in {"approve_beta", "approve_official", "reject"}:
            raise GatewayError("invalid_review_action", "审核动作无效。", http_status=400)
        with self._connect() as db:
            row = db.execute("SELECT * FROM submissions WHERE submission_id = ?", (submission_id,)).fetchone()
        if row is None:
            raise GatewayError("submission_not_found", "未找到对应投稿。", http_status=404)
        if action != "reject" and not row["gate_ok"]:
            raise GatewayError("gate_not_passed", "自动门禁未通过，不能审核上架。", http_status=409)

        published = None
        new_status = "rejected"
        if action in {"approve_beta", "approve_official"}:
            tier = "official" if action == "approve_official" else "community_beta"
            archive_path = self.submissions_dir / row["archive_path"]
            published = self.publish_archive(archive_path, trust_tier=tier, run_lua_stress=True)
            new_status = f"approved_{tier}"

        now = int(time.time())
        with self._connect() as db:
            db.execute(
                "UPDATE submissions SET review_status = ?, review_note = ?, reviewed_at = ? WHERE submission_id = ?",
                (new_status, note[:240], now, submission_id),
            )
        return {
            "submission_id": submission_id,
            "review_status": new_status,
            "published": published,
        }

    def takedown_pack(self, pack_id: str, *, version: str | None = None, reason: str = "") -> dict[str, Any]:
        if not PACK_ID_RE.fullmatch(pack_id):
            raise GatewayError("invalid_pack_ref", "能力包标识无效。", http_status=400)
        with self._connect() as db:
            if version:
                cur = db.execute(
                    "UPDATE packs SET status = 'taken_down', takedown_reason = ? WHERE pack_id = ? AND version = ?",
                    (reason[:240], pack_id, version),
                )
            else:
                cur = db.execute(
                    "UPDATE packs SET status = 'taken_down', takedown_reason = ? WHERE pack_id = ?",
                    (reason[:240], pack_id),
                )
            affected = cur.rowcount
        if affected == 0:
            raise GatewayError("pack_unavailable", "未找到目标能力包。", http_status=404)
        return {"pack_id": pack_id, "version": version, "taken_down_count": affected}

    def vote_wishlist(self, game_name: str, *, package_name: str, notes: str, voter_hash: str) -> dict[str, Any]:
        clean_game = game_name.strip()
        clean_pkg = package_name.strip()[:120]
        clean_notes = notes.strip()[:240]
        if not clean_game or len(clean_game) > 48:
            raise GatewayError("invalid_wishlist", "请填写 1 至 48 字的游戏名称。", http_status=422)
        if find_forbidden_wording(clean_game) or find_forbidden_wording(clean_notes):
            raise GatewayError("invalid_wishlist", "心愿单内容包含不支持的措辞。", http_status=422)
        now = int(time.time())
        with self._connect() as db:
            db.execute("BEGIN IMMEDIATE")
            existing_vote = db.execute(
                "SELECT 1 FROM wishlist_votes WHERE game_name = ? AND voter_hash = ?",
                (clean_game, voter_hash),
            ).fetchone()
            already_voted = existing_vote is not None
            if not already_voted:
                db.execute(
                    "INSERT INTO wishlist_votes (game_name, voter_hash, created_at) VALUES (?, ?, ?)",
                    (clean_game, voter_hash, now),
                )
                db.execute("""
                    INSERT INTO wishlist (game_name, package_name, notes, votes, updated_at)
                    VALUES (?, ?, ?, 1, ?)
                    ON CONFLICT(game_name) DO UPDATE SET
                        votes = votes + 1,
                        package_name = CASE WHEN excluded.package_name != '' THEN excluded.package_name ELSE package_name END,
                        notes = CASE WHEN excluded.notes != '' THEN excluded.notes ELSE notes END,
                        updated_at = excluded.updated_at
                """, (clean_game, clean_pkg, clean_notes, now))
            row = db.execute("SELECT * FROM wishlist WHERE game_name = ?", (clean_game,)).fetchone()
        return {
            "game_name": row["game_name"],
            "package_name": row["package_name"],
            "votes": row["votes"],
            "already_voted": already_voted,
        }

    def list_wishlist(self, limit: int = 30) -> list[dict[str, Any]]:
        with self._connect() as db:
            rows = db.execute(
                "SELECT game_name, package_name, notes, votes, updated_at FROM wishlist ORDER BY votes DESC, updated_at DESC LIMIT ?",
                (max(1, min(limit, 100)),),
            ).fetchall()
        return [dict(r) for r in rows]

    def submit_report(self, pack_id: str, version: str, reason: str, detail: str, reporter_hash: str) -> dict[str, Any]:
        if not PACK_ID_RE.fullmatch(pack_id) or not VERSION_RE.fullmatch(version):
            raise GatewayError("invalid_report", "能力包标识无效。", http_status=422)
        if reason not in _VALID_REPORT_REASONS:
            raise GatewayError("invalid_report", "反馈原因不在允许范围内。", http_status=422)
        now = int(time.time())
        with self._connect() as db:
            cur = db.execute(
                "INSERT INTO pack_reports (pack_id, version, reason, detail, reporter_hash, created_at) VALUES (?, ?, ?, ?, ?, ?)",
                (pack_id, version, reason, detail.strip()[:300], reporter_hash, now),
            )
            report_id = cur.lastrowid
        return {"report_id": report_id, "pack_id": pack_id, "version": version, "reason": reason}


def _stream_file(path: Path, digest: str, range_header: str | None) -> Response:
    size = path.stat().st_size
    start = 0
    if range_header:
        match = re.fullmatch(r"bytes=(\d+)-", range_header)
        if match is None or int(match[1]) >= size:
            return JSONResponse(
                {"error": {"code": "invalid_range"}},
                status_code=416,
                headers={"Content-Range": f"bytes */{size}"},
            )
        start = int(match[1])

    def chunks():
        with path.open("rb") as src:
            src.seek(start)
            remaining = size - start
            while remaining:
                block = src.read(min(65536, remaining))
                if not block:
                    raise IOError("Pack file truncated during transfer")
                remaining -= len(block)
                yield block

    headers = {
        "Content-Length": str(size - start),
        "Accept-Ranges": "bytes",
        "ETag": f'"{digest}"',
        "Cache-Control": "public, max-age=60",
    }
    if range_header:
        headers["Content-Range"] = f"bytes {start}-{size - 1}/{size}"
    return StreamingResponse(
        chunks(),
        media_type="application/octet-stream",
        headers=headers,
        status_code=206 if range_header else 200,
    )


def attach_capability_store(app, settings, public_quota, secure_scheme, authorization_matches):
    repository = CapabilityStoreRepository(settings.store_dir) if settings.store_dir else None
    app.state.capability_store = repository

    def require_store(request: Request) -> CapabilityStoreRepository:
        if settings.require_tls and not secure_scheme(request.scope):
            raise GatewayError("https_required", "Use HTTPS for this service.", http_status=426)
        if repository is None:
            raise GatewayError("store_unconfigured", "能力商店服务尚未配置。", http_status=503)
        return repository

    def require_public_or_device(request: Request) -> None:
        if authorization_matches(request.headers.get("authorization"), settings.device_tokens):
            return
        if not settings.store_public:
            raise GatewayError("unauthorized", "此设备尚未获得商店访问权限。", http_status=401)

    def require_creator(request: Request) -> str:
        header = request.headers.get("authorization")
        if authorization_matches(header, settings.store_admin_tokens):
            return "admin"
        if authorization_matches(header, settings.store_creator_tokens):
            token = (header or "").partition(" ")[2]
            return "creator:" + hashlib.sha256(token.encode("utf-8")).hexdigest()[:12]
        raise GatewayError("creator_auth_required", "向公共商店投稿需要创作者登录凭证。", http_status=401)

    def require_admin(request: Request) -> None:
        if not authorization_matches(request.headers.get("authorization"), settings.store_admin_tokens):
            raise GatewayError("admin_auth_required", "该操作仅限商店维护者执行。", http_status=403)

    @app.get("/v1/store/catalog")
    async def store_catalog(request: Request) -> Response:
        repo = require_store(request)
        require_public_or_device(request)
        package_filter = request.query_params.get("package")
        tier_filter = request.query_params.get("tier")
        items = await asyncio.to_thread(repo.list_catalog, package_filter=package_filter, tier_filter=tier_filter)
        payload = {"schema_version": 1, "packs": items}
        body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        etag = f'"{hashlib.sha256(body).hexdigest()}"'
        if request.headers.get("if-none-match") == etag:
            return Response(status_code=304, headers={"ETag": etag, "Cache-Control": "no-cache"})
        return Response(content=body, media_type="application/json", headers={"ETag": etag, "Cache-Control": "no-cache"})

    @app.get("/v1/store/packs/{pack_id}/{version}/archive")
    async def store_pack_archive(request: Request, pack_id: str, version: str) -> Response:
        repo = require_store(request)
        require_public_or_device(request)
        path, digest = await asyncio.to_thread(repo.get_active_pack_file, pack_id, version, None)
        return _stream_file(path, digest, request.headers.get("range"))

    @app.get("/v1/store/packs/{pack_id}/{version}/files/{rel_path:path}")
    async def store_pack_file(request: Request, pack_id: str, version: str, rel_path: str) -> Response:
        repo = require_store(request)
        require_public_or_device(request)
        path, digest = await asyncio.to_thread(repo.get_active_pack_file, pack_id, version, rel_path)
        return _stream_file(path, digest, request.headers.get("range"))

    @app.post("/v1/store/submissions")
    async def store_submit(request: Request) -> JSONResponse:
        repo = require_store(request)
        submitter_id = require_creator(request)
        raw = await request.body()
        result = await asyncio.to_thread(repo.create_submission, raw, submitter_id)
        status = 201 if result["gate_report"]["ok"] else 422
        return JSONResponse(result, status_code=status)

    @app.post("/v1/store/submissions/{submission_id}/review")
    async def store_review(request: Request, submission_id: str) -> JSONResponse:
        repo = require_store(request)
        require_admin(request)
        try:
            body = await request.json()
        except Exception:
            raise GatewayError("invalid_request", "请求必须为有效 JSON。", http_status=400) from None
        action = str(body.get("action", ""))
        note = str(body.get("note", ""))
        result = await asyncio.to_thread(repo.review_submission, submission_id, action=action, note=note)
        return JSONResponse(result)

    @app.post("/v1/store/packs/{pack_id}/takedown")
    async def store_takedown(request: Request, pack_id: str) -> JSONResponse:
        repo = require_store(request)
        require_admin(request)
        try:
            body = await request.json()
        except Exception:
            body = {}
        version = body.get("version")
        reason = str(body.get("reason", ""))
        result = await asyncio.to_thread(repo.takedown_pack, pack_id, version=version, reason=reason)
        return JSONResponse(result)

    @app.get("/v1/store/wishlist")
    async def store_wishlist_list(request: Request) -> JSONResponse:
        repo = require_store(request)
        require_public_or_device(request)
        items = await asyncio.to_thread(repo.list_wishlist)
        return JSONResponse({"schema_version": 1, "items": items})

    @app.post("/v1/store/wishlist")
    async def store_wishlist_vote(request: Request) -> JSONResponse:
        repo = require_store(request)
        require_public_or_device(request)
        voter_hash = installation_key(request.headers.get("x-sensefield-installation"))
        if public_quota is not None:
            try:
                await asyncio.to_thread(public_quota.charge, "store-wishlist:" + voter_hash)
            except PublicQuotaExceeded:
                raise GatewayError("store_quota_exceeded", "请求过于频繁，请稍后重试。", http_status=429) from None
        try:
            body = await request.json()
        except Exception:
            raise GatewayError("invalid_request", "请求必须为有效 JSON。", http_status=400) from None
        result = await asyncio.to_thread(
            repo.vote_wishlist,
            str(body.get("game_name", "")),
            package_name=str(body.get("package_name", "")),
            notes=str(body.get("notes", "")),
            voter_hash=voter_hash,
        )
        return JSONResponse(result, status_code=201)

    @app.post("/v1/store/reports")
    async def store_report(request: Request) -> JSONResponse:
        repo = require_store(request)
        require_public_or_device(request)
        reporter_hash = installation_key(request.headers.get("x-sensefield-installation"))
        if public_quota is not None:
            try:
                await asyncio.to_thread(public_quota.charge, "store-report:" + reporter_hash)
            except PublicQuotaExceeded:
                raise GatewayError("store_quota_exceeded", "反馈过于频繁，请稍后重试。", http_status=429) from None
        try:
            body = await request.json()
        except Exception:
            raise GatewayError("invalid_request", "请求必须为有效 JSON。", http_status=400) from None
        result = await asyncio.to_thread(
            repo.submit_report,
            str(body.get("pack_id", "")),
            str(body.get("version", "")),
            str(body.get("reason", "")),
            str(body.get("detail", "")),
            reporter_hash,
        )
        return JSONResponse(result, status_code=201)
