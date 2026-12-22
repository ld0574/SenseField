"""SenseField capability pack (.sfpack v1) schema, validation, security gate, and builder."""

from .schema import (
    ORIENTATIONS,
    PRIMITIVES,
    SFPACK_SCHEMA_VERSION,
    TRUST_TIERS,
    ValidationReport,
    compute_manifest,
    validate_pack_metadata,
    validate_pipeline,
    verify_sfpack_archive,
    verify_sfpack_directory,
)
from .lua_gate import (
    LuaAuditResult,
    LuaStressResult,
    audit_lua_source,
    find_native_runtime_library,
    stress_test_lua_native,
)
from .builder import (
    build_sfpack_directory,
    build_sfpack_zip,
    export_yolox_training_recipe,
    extract_roi_descriptor_rgba,
)
from .templates import STARTER_TEMPLATES, build_starter_pack
from .replay import ReplayFrameResult, replay_sfpack_on_images

__all__ = [
    "SFPACK_SCHEMA_VERSION",
    "TRUST_TIERS",
    "PRIMITIVES",
    "ORIENTATIONS",
    "ValidationReport",
    "compute_manifest",
    "validate_pack_metadata",
    "validate_pipeline",
    "verify_sfpack_directory",
    "verify_sfpack_archive",
    "LuaAuditResult",
    "LuaStressResult",
    "audit_lua_source",
    "find_native_runtime_library",
    "stress_test_lua_native",
    "extract_roi_descriptor_rgba",
    "build_sfpack_directory",
    "build_sfpack_zip",
    "export_yolox_training_recipe",
    "STARTER_TEMPLATES",
    "build_starter_pack",
    "ReplayFrameResult",
    "replay_sfpack_on_images",
]
