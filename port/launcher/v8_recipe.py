# SPDX-License-Identifier: GPL-2.0-or-later
"""Isolated qualification worker. Never installs a shader or opens a runtime cache.

No compiler runs on import. Call generate only in an authorized hardware window.
Plans contain hashes/positions, never archived shader instructions or operands.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

RECIPE = "ce1675e0-v8-roundtrip-1"
ORIGINAL = "300fc783be1acc90fa1060636ca93f1be0e492732bce7df06ccb1093396f58e4"
GCN = "ce082a4f1f465b0611e6046360a6704e88f1efc0b115be6bfb20969dab2154aa"
REFERENCE = "b13acf381d67046e235a369bf78989bb2984a50dc305366c5bc80be5fd9e7350"
TOOLS = ("spirv-cross", "glslc", "spirv-dis", "spirv-as", "spirv-val")


class Refused(ValueError):
    pass


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonical(value) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":"),
                      allow_nan=False).encode("utf-8")


def lines_of(text: str) -> list[str]:
    return text.replace("\r\n", "\n").splitlines()


def instruction(line: str):
    # Comments are not part of the guarded instruction. Operands are never exported.
    match = re.fullmatch(r"\s*(?:(%\S+)\s*=\s*)?(Op\w+)(?:\s+(.*?))?\s*",
                         line.split(";", 1)[0])
    return (match[1], match[2], (match[3] or "").split()) if match else None


def signature(text: str) -> str:
    return digest(("\n".join(lines_of(text)) + "\n").encode())


def make_stage_plan(text: str, expected: dict[str, int]) -> dict:
    sites = []
    for number, line in enumerate(lines_of(text)):
        parsed = instruction(line)
        if parsed and parsed[1] in expected:
            sites.append({"line": number, "op": parsed[1],
                          "operands_sha256": digest(canonical(parsed))})
    for op, count in expected.items():
        if sum(s["op"] == op for s in sites) != count:
            raise Refused("unexpected correction count: " + op)
    return {"assembly_sha256": signature(text), "sites": sites}


def correct(text: str, plan: dict, replacements: dict[str, str],
            expected: dict[str, int]) -> str:
    if plan != make_stage_plan(text, expected):
        raise Refused("unrecognized instruction fingerprint or correction plan")
    lines = lines_of(text)
    for site in plan["sites"]:
        # Replace the parsed opcode token at one prevalidated location only.
        lines[site["line"]] = re.sub(r"\b" + site["op"] + r"\b",
                                    replacements[site["op"]], lines[site["line"]], count=1)
    return "\n".join(lines) + "\n"


def restore_float_mode(text: str) -> str:
    lines = lines_of(text)
    parsed = [instruction(line) for line in lines]
    if any(p and "SignedZeroInfNanPreserve" in p[2] for p in parsed):
        raise Refused("unexpected preexisting float preservation")
    caps = [i for i, p in enumerate(parsed) if p == (None, "OpCapability", ["Shader"])]
    modes = [(i, p) for i, p in enumerate(parsed) if p and p[1] == "OpExecutionMode"
             and p[2][1:] == ["LocalSize", "16", "16", "1"]]
    entries = [p for p in parsed if p and p[1] == "OpEntryPoint"]
    if len(caps) != 1 or len(modes) != 1 or len(entries) != 1:
        raise Refused("unexpected entry point or execution mode")
    mode_index, mode = modes[0]
    if entries[0][2][:2] != ["GLCompute", mode[2][0]]:
        raise Refused("entry point mismatch")
    for index, value in sorted([
        (caps[0] + 1, "               OpCapability SignedZeroInfNanPreserve"),
        (mode_index + 1, "               OpExecutionMode " + mode[2][0] +
         " SignedZeroInfNanPreserve 32")], reverse=True):
        lines.insert(index, value)
    return "\n".join(lines) + "\n"


ATOMS = {"OpAtomicUMin": 1, "OpAtomicUMax": 1}
COMPARES = {"OpFUnordNotEqual": 4}


def check_context(context: dict) -> None:
    required = ("game_version", "specialization_sha256", "resource_interface_sha256",
                "execution_profile_sha256", "subgroup_policy_sha256",
                "capabilities_sha256", "recompiler_build_sha256", "device_driver_sha256")
    if any(not isinstance(context.get(k), str) or not context[k] for k in required):
        raise Refused("incomplete renderer eligibility context")
    for key in required[1:]:
        if not re.fullmatch("[0-9a-f]{64}", context[key]):
            raise Refused("invalid context fingerprint: " + key)
    if (context.get("gcn_sha256") != GCN or context.get("program") != "ce1675e0"
            or context.get("gcn_bytes") != 7312 or context.get("other_transforms") != []):
        raise Refused("unsupported program or transformation composition")


def generation_key(context: dict, plan: dict, tools: dict) -> str:
    check_context(context)
    return digest(canonical({"recipe": RECIPE, "context": context, "plan": plan,
                             "tools": {k: tools[k]["sha256"] for k in TOOLS},
                             "input": ORIGINAL}))


def generate(original: Path, context: dict, plan: dict, tools: dict,
             output_parent: Path, *, authorized_window: bool = False) -> dict:
    """Qualification only; produces an UNQUALIFIED directory, never a runtime entry.

    The caller must independently verify renderer context and own the hardware lock.
    An acknowledgement flag cannot acquire or authorize that lock.
    """
    if not authorized_window:
        raise Refused("compilation requires a separately authorized hardware window")
    check_context(context)
    if plan.get("recipe") != RECIPE or plan.get("original_sha256") != ORIGINAL:
        raise Refused("unknown recipe")
    data = original.read_bytes()
    if len(data) != 22484 * 4 or digest(data) != ORIGINAL:
        raise Refused("unknown translated shader")
    for name in TOOLS:
        spec = tools[name]
        path = Path(spec["path"])
        if not path.is_absolute() or digest(path.read_bytes()) != spec["sha256"]:
            raise Refused("unrecognized tool: " + name)
    key = generation_key(context, plan, tools)
    output_parent.mkdir(parents=True, exist_ok=True)
    # mkdtemp gives concurrent attempts separate state. No qualified cache is touched.
    work = Path(tempfile.mkdtemp(prefix="unqualified-" + key[:12] + "-", dir=output_parent))
    attempts = []

    def run(name, *args):
        # Explicit argv, no shell, finite waits, diagnostics on disk.
        with (work / (str(len(attempts)) + ".log")).open("wb") as log:
            attempts.append(name)
            subprocess.run([tools[name]["path"], *map(str, args)], cwd=work,
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)

    def validate(name):
        run("spirv-val", "--target-env", "vulkan1.3", work / name)

    try:
        (work / "original.spv").write_bytes(data)
        validate("original.spv")
        run("spirv-cross", "--vulkan-semantics", "--version", "460",
            work / "original.spv", "--output", work / "roundtrip.comp")
        run("glslc", "--target-env=vulkan1.3", "-O", "-fshader-stage=compute",
            work / "roundtrip.comp", "-o", work / "v0.spv")
        validate("v0.spv")
        run("spirv-dis", work / "v0.spv", "-o", work / "v0.spvasm")
        raw = (work / "v0.spvasm").read_text(encoding="utf-8")
        fixed = correct(raw, plan["atomic_stage"],
                        {"OpAtomicUMin": "OpAtomicSMin", "OpAtomicUMax": "OpAtomicSMax"}, ATOMS)
        (work / "v4.spvasm").write_text(fixed, encoding="ascii")
        run("spirv-as", "--target-env", "vulkan1.3", work / "v4.spvasm", "-o", work / "v4.spv")
        validate("v4.spv")
        (work / "v7.spvasm").write_text(restore_float_mode(fixed), encoding="ascii")
        run("spirv-as", "--target-env", "vulkan1.3", work / "v7.spvasm", "-o", work / "v7.spv")
        validate("v7.spv")
        run("spirv-dis", work / "v7.spv", "-o", work / "v7.dis.spvasm")
        final = correct((work / "v7.dis.spvasm").read_text(encoding="utf-8"),
                        plan["compare_stage"], {"OpFUnordNotEqual": "OpFOrdNotEqual"}, COMPARES)
        (work / "v8.spvasm").write_text(final, encoding="ascii")
        run("spirv-as", "--target-env", "vulkan1.3", work / "v8.spvasm", "-o", work / "candidate.spv")
        validate("candidate.spv")
        result = (work / "candidate.spv").read_bytes()
        receipt = {"state": "UNQUALIFIED", "recipe": RECIPE, "key": key,
                   "result_sha256": digest(result), "result_bytes": len(result),
                   "byte_identical_reference": digest(result) == REFERENCE,
                   "correctness_qualified": False, "performance_qualified": False}
        (work / "receipt.tmp").write_bytes(canonical(receipt))
        os.replace(work / "receipt.tmp", work / "receipt.json")
        return {**receipt, "private_directory": str(work)}
    except Exception:
        (work / "FAILED.json").write_bytes(canonical({"state": "FAILED", "attempted": attempts}))
        raise
