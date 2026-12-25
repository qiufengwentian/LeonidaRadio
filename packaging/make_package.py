"""Build a byte-reproducible LeonidaRadio test ZIP from an installed stage."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import struct
import sys
import tempfile
import zipfile
import zlib


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def verify_toolchain(manifest: dict) -> None:
    expected = manifest["archive"]["creator"]
    actual = {
        "python": platform.python_version(),
        "zlib_runtime": zlib.ZLIB_RUNTIME_VERSION,
    }
    if actual != expected:
        raise ValueError(
            "Reproducible archive toolchain mismatch: "
            f"expected {expected}, got {actual}"
        )


def verify_amd64_dll(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 256 or data[:2] != b"MZ":
        raise ValueError(f"Production ASI is not a Windows PE binary: {path}")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset + 24 > len(data) or data[pe_offset : pe_offset + 4] != b"PE\0\0":
        raise ValueError(f"Production ASI has no PE header: {path}")
    machine, _, _, _, _, _, characteristics = struct.unpack_from(
        "<HHIIIHH", data, pe_offset + 4
    )
    if machine != 0x8664 or not characteristics & 0x2000:
        raise ValueError(f"Production ASI is not an AMD64 DLL: {path}")


def expected_layout(manifest: dict) -> tuple[set[str], set[str]]:
    companion = manifest["companion"]
    files = {manifest["executable"]}
    directories = {companion}
    for relative in manifest["files"]:
        installed = f"{companion}/{relative}"
        files.add(installed)
        parent = Path(installed).parent
        while parent.as_posix() not in ("", "."):
            directories.add(parent.as_posix())
            parent = parent.parent
    for relative in manifest["directories"]:
        installed = f"{companion}/{relative}"
        directories.add(installed)
        parent = Path(installed).parent
        while parent.as_posix() not in ("", "."):
            directories.add(parent.as_posix())
            parent = parent.parent
    return files, directories


def inspect_stage(
    stage: Path, manifest: dict, source_root: Path, asi_source: Path
) -> tuple[list[str], list[str]]:
    if asi_source.name != manifest["executable"]:
        raise ValueError(
            "Production ASI must be the real LeonidaRadio target output named "
            f"{manifest['executable']}, got {asi_source.name}"
        )
    if not stage.is_dir():
        raise ValueError(f"Install stage does not exist: {stage}")
    expected_files, expected_dirs = expected_layout(manifest)
    actual_files: set[str] = set()
    actual_dirs: set[str] = set()
    for current, child_dirs, child_files in os.walk(stage, followlinks=False):
        current_path = Path(current)
        for name in child_dirs:
            item = current_path / name
            if item.is_symlink():
                raise ValueError(f"Symlink is not allowed in package: {item}")
            actual_dirs.add(item.relative_to(stage).as_posix())
        for name in child_files:
            item = current_path / name
            if item.is_symlink() or not item.is_file():
                raise ValueError(f"Regular file required in package: {item}")
            actual_files.add(item.relative_to(stage).as_posix())
    if actual_files != expected_files:
        raise ValueError(
            "Installed file set differs from package manifest: "
            f"missing={sorted(expected_files - actual_files)}, "
            f"unexpected={sorted(actual_files - expected_files)}"
        )
    if actual_dirs != expected_dirs:
        raise ValueError(
            "Installed directory set differs from package manifest: "
            f"missing={sorted(expected_dirs - actual_dirs)}, "
            f"unexpected={sorted(actual_dirs - expected_dirs)}"
        )

    executable = stage / manifest["executable"]
    verify_amd64_dll(executable)
    if sha256(executable) != sha256(asi_source):
        raise ValueError("Installed ASI differs from the requested production binary")
    companion = manifest["companion"]
    for relative, source in manifest["files"].items():
        installed = stage / companion / relative
        expected_source = source_root / source
        if not expected_source.is_file():
            raise ValueError(f"Manifest source is missing: {expected_source}")
        if installed.read_bytes() != expected_source.read_bytes():
            raise ValueError(f"Installed asset differs from its manifest source: {relative}")
        if installed.stat().st_size == 0:
            raise ValueError(f"Installed asset is empty: {relative}")
        if relative.endswith(".json"):
            json.loads(installed.read_text(encoding="utf-8"))
    return sorted(actual_files), sorted(actual_dirs)


def zip_info(name: str, is_directory: bool, timestamp: tuple[int, ...]) -> zipfile.ZipInfo:
    info = zipfile.ZipInfo(name, date_time=timestamp)
    info.create_system = 3
    info.external_attr = ((0o040755 if is_directory else 0o100644) << 16)
    if is_directory:
        info.external_attr |= 0x10
        info.compress_type = zipfile.ZIP_STORED
    else:
        info.compress_type = zipfile.ZIP_DEFLATED
    return info


def write_archive(
    stage: Path, output: Path, manifest: dict, files: list[str], directories: list[str]
) -> dict:
    archive_spec = manifest["archive"]
    timestamp = tuple(archive_spec["timestamp"])
    level = int(archive_spec["compression_level"])
    entries = [(name + "/", True) for name in directories]
    entries.extend((name, False) for name in files)
    entries.sort(key=lambda item: item[0].encode("utf-8"))

    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{output.name}.", suffix=".partial", dir=output.parent
    )
    os.close(descriptor)
    temporary = Path(temporary_name)
    try:
        with zipfile.ZipFile(
            temporary,
            mode="w",
            compression=zipfile.ZIP_DEFLATED,
            compresslevel=level,
            allowZip64=True,
            strict_timestamps=True,
        ) as archive:
            archive.comment = b"LeonidaRadio reproducible test package\n"
            for name, is_directory in entries:
                data = b"" if is_directory else (stage / name).read_bytes()
                archive.writestr(
                    zip_info(name, is_directory, timestamp),
                    data,
                    compress_type=zipfile.ZIP_STORED if is_directory else zipfile.ZIP_DEFLATED,
                    compresslevel=None if is_directory else level,
                )
        os.replace(temporary, output)
    except BaseException:
        temporary.unlink(missing_ok=True)
        raise
    return {
        "archive": str(output.resolve()),
        "bytes": output.stat().st_size,
        "sha256": sha256(output),
        "files": len(files),
        "directories": len(directories),
        "python": platform.python_version(),
        "zlib_runtime": zlib.ZLIB_RUNTIME_VERSION,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--check-toolchain", action="store_true")
    parser.add_argument("--stage", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--source-root", type=Path)
    parser.add_argument("--asi-source", type=Path)
    options = parser.parse_args()
    manifest = json.loads(options.manifest.read_text(encoding="utf-8"))
    verify_toolchain(manifest)
    if options.check_toolchain:
        print(json.dumps({"toolchain": manifest["archive"]["creator"]}, ensure_ascii=False))
        return 0
    for field in ("stage", "output", "source_root", "asi_source"):
        if getattr(options, field) is None:
            parser.error(f"--{field.replace('_', '-')} is required when building")
    files, directories = inspect_stage(
        options.stage, manifest, options.source_root, options.asi_source
    )
    result = write_archive(options.stage, options.output, manifest, files, directories)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, json.JSONDecodeError, zipfile.BadZipFile) as error:
        print(f"PACKAGING FAILED: {error}", file=sys.stderr)
        sys.exit(1)
