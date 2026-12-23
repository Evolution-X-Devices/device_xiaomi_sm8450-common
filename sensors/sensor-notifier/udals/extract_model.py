#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
"""Extract schema-driven UDALS model parameters from a stock ELF using a device spec.

Reads only IEEE-754 double tables, never executable code. Device-specific ELF
digests, virtual addresses, and algorithm parameters live in each device tree's
spec rather than in sm8450-common.
"""

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct


class Elf:
    # Default image_base=0x100000 matches Ghidra's default ELF64 PIE load base.
    def __init__(self, path, image_base=0x100000):
        self.data = Path(path).read_bytes()
        if len(self.data) < 64 or self.data[:6] != b"\x7fELF\x02\x01":
            raise ValueError("Expected a little-endian ELF64 file")
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        self.image_base = image_base
        phoff = struct.unpack_from("<Q", self.data, 32)[0]
        entsize, count = struct.unpack_from("<HH", self.data, 54)
        if entsize < 56 or phoff + count * entsize > len(self.data):
            raise ValueError("Malformed or truncated ELF64 program header table")
        self.segments = []
        for i in range(count):
            kind, _, offset, address, _, size, _, _ = struct.unpack_from(
                "<IIQQQQQQ", self.data, phoff + i * entsize
            )
            if kind == 1:
                if offset + size > len(self.data):
                    raise ValueError("Truncated ELF64 PT_LOAD segment")
                self.segments.append((address, offset, size))

    def doubles(self, address, count=1):
        if count < 0:
            raise ValueError(f"Negative double count {count} at address {address:#x}")
        va = address
        offset_va = address - self.image_base
        for base, offset, size in self.segments:
            if base <= offset_va and offset_va + count * 8 <= base + size:
                values = list(
                    struct.unpack_from(
                        f"<{count}d", self.data, offset + offset_va - base
                    )
                )
                if not all(math.isfinite(v) for v in values):
                    raise ValueError(f"Non-finite double value at address {va:#x}")
                return values
        raise ValueError(f"Unmapped model address {va:#x}")

    def scalar(self, address):
        return self.doubles(address)[0]


def _addr(value):
    return int(value, 0) if isinstance(value, str) else int(value)


def _resolve_scalar(elf, value):
    if isinstance(value, dict) and "addr" in value:
        return elf.scalar(_addr(value["addr"]))
    return float(value)


def _extract_network(elf, net_spec):
    base = _addr(net_spec["base"])
    widths = list(net_spec["layers"])
    if not widths:
        raise ValueError("UDALS network spec must define at least one layer")
    outputs = widths[-1]
    if "output_bias" in net_spec and len(net_spec["output_bias"]) != outputs:
        raise ValueError(
            f"output_bias length {len(net_spec['output_bias'])} != outputs {outputs}"
        )
    if len(net_spec["exponent"]) != outputs:
        raise ValueError(
            f"exponent length {len(net_spec['exponent'])} != outputs {outputs}"
        )
    if "divisor" in net_spec and len(net_spec["divisor"]) != outputs:
        raise ValueError(
            f"divisor length {len(net_spec['divisor'])} != outputs {outputs}"
        )
    layers = []
    inputs = 4
    for index, width in enumerate(widths):
        weights = elf.doubles(base, inputs * width)
        base += inputs * width * 8
        if index + 1 == len(widths) and "output_bias" in net_spec:
            biases = [_resolve_scalar(elf, v) for v in net_spec["output_bias"]]
        else:
            biases = elf.doubles(base, width)
            base += width * 8
        layers.append(
            {"inputs": inputs, "outputs": width, "weights": weights, "bias": biases}
        )
        inputs = width

    net = {
        "layers": layers,
        "exponent": [_resolve_scalar(elf, v) for v in net_spec["exponent"]],
        "divisor": (
            [_resolve_scalar(elf, v) for v in net_spec["divisor"]]
            if "divisor" in net_spec
            else [1.0] * outputs
        ),
        "negative": net_spec.get("negative", "allow"),
    }
    if "max_dbv" in net_spec and net_spec["max_dbv"] is not None:
        net["max_dbv"] = int(net_spec["max_dbv"])
    return net


def _load_spec(spec):
    if isinstance(spec, (str, Path)):
        return json.loads(Path(spec).read_text(encoding="utf-8"))
    return spec


def _expected_sha256(spec):
    expected_sha = spec.get("sha256")
    if not isinstance(expected_sha, str) or not expected_sha.strip():
        raise ValueError("UDALS_SPEC must define a non-empty 'sha256' digest")
    return expected_sha.strip().lower()


def _reject_json_constant(token):
    raise ValueError(f"Non-finite JSON constant not allowed: {token}")


def _is_strict_int(value):
    return type(value) is int


def _validate_existing_model(existing, spec):
    expected_sha = _expected_sha256(spec)
    if not isinstance(existing, dict):
        return False
    if (
        not _is_strict_int(existing.get("version"))
        or existing.get("version") != 1
        or existing.get("source_sha256") != expected_sha
        or not _is_strict_int(existing.get("grid"))
        or existing.get("grid") != int(spec["grid"])
        or not _is_strict_int(existing.get("block_size"))
        or existing.get("block_size") != int(spec.get("block_size", 5))
        or existing.get("input_transform") != spec["input_transform"]
        or existing.get("routing") != spec["routing"]
    ):
        return False
    gamma = existing.get("gamma")
    if isinstance(gamma, bool) or not isinstance(gamma, (int, float)) or not math.isfinite(gamma):
        return False
    grid_cells = int(spec["grid"]) * int(spec["grid"])
    spatial = existing.get("spatial")
    if (
        not isinstance(spatial, list)
        or len(spatial) != 3
        or any(not isinstance(ch, list) or len(ch) != grid_cells for ch in spatial)
    ):
        return False
    networks = existing.get("networks")
    if not isinstance(networks, list) or len(networks) != len(spec["networks"]):
        return False
    for net in networks:
        if not isinstance(net, dict) or not isinstance(net.get("layers"), list) or not net["layers"]:
            return False
    if "sensor_owner" in spec and existing.get("sensor_owner") != spec["sensor_owner"]:
        return False
    if "msg_unknown1" in spec and _is_strict_int(spec["msg_unknown1"]) and (
        not _is_strict_int(existing.get("msg_unknown1"))
        or existing.get("msg_unknown1") != spec["msg_unknown1"]
    ):
        return False
    if "normal_max_dbv" in spec and (
        not _is_strict_int(existing.get("normal_max_dbv"))
        or existing.get("normal_max_dbv") != spec["normal_max_dbv"]
    ):
        return False
    return True


def extract(path, spec):
    spec = _load_spec(spec)
    expected_sha = _expected_sha256(spec)
    elf = Elf(path, image_base=_addr(spec.get("image_base", 0x100000)))
    if elf.sha256 != expected_sha:
        raise ValueError(
            f"Unsupported citsensor binary: got {elf.sha256}, expected {expected_sha}; "
            "update UDALS_SPEC for this dump (do not update sha256 without revalidating "
            "addresses and algorithm) or remove udals-model.json from "
            "proprietary-files.txt to fall back to passthrough"
        )

    grid = int(spec["grid"])
    cells = grid * grid
    spatial = []
    for entry in spec["spatial"]:
        if isinstance(entry, dict):
            spatial.append(
                elf.doubles(_addr(entry["addr"]), int(entry.get("count", cells)))
            )
        else:
            spatial.append(elf.doubles(_addr(entry), cells))

    model = {
        "version": 1,
        "source_sha256": elf.sha256,
        "grid": grid,
        "block_size": int(spec.get("block_size", 5)),
        "gamma": _resolve_scalar(elf, spec["gamma"]),
        "spatial": spatial,
        "input_transform": spec["input_transform"],
        "routing": spec["routing"],
        "networks": [_extract_network(elf, n) for n in spec["networks"]],
    }
    if "sensor_owner" in spec:
        model["sensor_owner"] = spec["sensor_owner"]
    if "msg_unknown1" in spec:
        spec_u1 = spec["msg_unknown1"]
        if isinstance(spec_u1, bool):
            raise ValueError("msg_unknown1 must be a non-negative integer, not bool")
        raw_u1 = _resolve_scalar(elf, spec_u1)
        if not math.isfinite(raw_u1) or not raw_u1.is_integer() or raw_u1 < 0:
            raise ValueError(f"msg_unknown1 must be a non-negative integer, got {raw_u1}")
        model["msg_unknown1"] = int(raw_u1)
    if "normal_max_dbv" in spec:
        model["normal_max_dbv"] = int(spec["normal_max_dbv"])
    if "input_offset" in spec:
        model["input_offset"] = [
            _resolve_scalar(elf, v) for v in spec["input_offset"]
        ]
    if "input_divisor" in spec:
        model["input_divisor"] = [
            _resolve_scalar(elf, v) for v in spec["input_divisor"]
        ]
    if "lux" in spec:
        lux = {}
        for k, v in spec["lux"].items():
            lux[k] = _resolve_scalar(elf, v) if isinstance(v, dict) else v
        model["lux"] = lux
    if "filter" in spec:
        flt = {}
        for k, v in spec["filter"].items():
            if k == "deadband_tiers":
                tiers = []
                for tier in v:
                    out_tier = {"ratio": _resolve_scalar(elf, tier["ratio"])}
                    if "below" in tier and tier["below"] is not None:
                        out_tier["below"] = _resolve_scalar(elf, tier["below"])
                    tiers.append(out_tier)
                flt[k] = tiers
            else:
                flt[k] = _resolve_scalar(elf, v) if isinstance(v, dict) else v
        model["filter"] = flt
    return model


def fixup_model(ctx, file, file_path, spec, *args, **kwargs):
    spec = _load_spec(spec)
    path = Path(file_path)
    raw = path.read_bytes()
    if raw[:6] == b"\x7fELF\x02\x01":
        model = extract(path, spec)
        path.write_text(
            json.dumps(model, separators=(",", ":"), allow_nan=False) + "\n",
            encoding="utf-8",
        )
        return
    try:
        existing = json.loads(raw.decode("utf-8"), parse_constant=_reject_json_constant)
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise ValueError(
            "Expected a little-endian ELF64 citsensorservice binary or valid "
            "udals-model.json"
        ) from exc
    if not _validate_existing_model(existing, spec):
        raise ValueError(
            "Existing udals-model.json does not match UDALS_SPEC/sha256; "
            "re-extract from stock citsensorservice ELF"
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("spec", help="Path to device UDALS extraction spec JSON")
    parser.add_argument("input", help="Path to stock citsensorservice ELF")
    parser.add_argument("output", help="Destination udals-model.json path")
    args = parser.parse_args()
    Path(args.output).write_text(
        json.dumps(extract(args.input, args.spec), separators=(",", ":"), allow_nan=False)
        + "\n",
        encoding="utf-8",
    )
