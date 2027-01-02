#!/usr/bin/env python3
"""Deterministic machine metadata shared by benchmark harnesses.

The metadata contains only stable host facts (OS/kernel identity, CPU model,
CPU count, memory size, page size, CPU feature digest, libc) and never
timestamps, hostnames, process ids, or paths.  A SHA-256 fingerprint over the
hardware/OS fields pins a receipt or regression baseline to one machine
class so timings recorded on unrelated hardware are never compared silently.
"""
from __future__ import annotations

import hashlib
import json
import os
import platform
from pathlib import Path

SCHEMA_VERSION = 1


def _read_cpuinfo() -> dict[str, str]:
  out: dict[str, str] = {}
  try:
    text = Path("/proc/cpuinfo").read_text(encoding="utf-8",
                                           errors="replace")
  except OSError:
    return out
  for line in text.splitlines():
    if not line.strip():
      continue
    key, sep, value = line.partition(":")
    if not sep:
      continue
    key = key.strip()
    value = value.strip()
    if key == "model name" and "cpu_model" not in out:
      out["cpu_model"] = value
    elif key == "vendor_id" and "cpu_vendor" not in out:
      out["cpu_vendor"] = value
    elif key == "flags" and "cpu_flags" not in out:
      out["cpu_flags"] = " ".join(sorted(set(value.split())))
  return out


def memory_gib() -> float | None:
  try:
    text = Path("/proc/meminfo").read_text(encoding="utf-8")
  except OSError:
    return None
  for line in text.splitlines():
    if line.startswith("MemTotal:"):
      parts = line.split()
      if len(parts) >= 2:
        try:
          return round(int(parts[1]) / (1024.0 * 1024.0), 3)
        except ValueError:
          return None
  return None


def page_size() -> int:
  try:
    return int(os.sysconf("SC_PAGE_SIZE"))
  except (ValueError, OSError, AttributeError):
    return 0


def host_info() -> dict:
  cpu = _read_cpuinfo()
  libc_name, libc_version = platform.libc_ver()
  flags = cpu.get("cpu_flags", "")
  info = {
      "schema_version": SCHEMA_VERSION,
      "platform": platform.platform(),
      "system": platform.system(),
      "release": platform.release(),
      "machine": platform.machine(),
      "processor": platform.processor() or cpu.get("cpu_model", "unknown"),
      "cpu_model": cpu.get("cpu_model", platform.processor() or "unknown"),
      "cpu_vendor": cpu.get("cpu_vendor", "unknown"),
      "cpu_flags_sha256": hashlib.sha256(flags.encode("utf-8")).hexdigest(),
      "cpu_count": os.cpu_count() or 0,
      "memory_gib": memory_gib(),
      "page_size": page_size(),
      "libc": (f"{libc_name} {libc_version}".strip()
               if libc_name or libc_version else "unknown"),
  }
  return info


def host_fingerprint(info: dict | None = None) -> str:
  host = host_info() if info is None else info
  stable = {
      "system": host.get("system"),
      "release": host.get("release"),
      "machine": host.get("machine"),
      "cpu_model": host.get("cpu_model"),
      "cpu_vendor": host.get("cpu_vendor"),
      "cpu_flags_sha256": host.get("cpu_flags_sha256"),
      "cpu_count": host.get("cpu_count"),
      "memory_gib": host.get("memory_gib"),
      "page_size": host.get("page_size"),
  }
  blob = json.dumps(stable, sort_keys=True, separators=(",", ":"))
  return hashlib.sha256(blob.encode("utf-8")).hexdigest()


def host_metadata() -> dict:
  info = host_info()
  info["fingerprint_sha256"] = host_fingerprint(info)
  return info
