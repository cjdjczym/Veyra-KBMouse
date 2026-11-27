"""Stage the two Veyra 2.2.1 NR backends before generating a KBMouse package manifest."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import zipfile


RELEASE = "https://github.com/Likely7/Veyra-NRVideo/releases/tag/v2.2.1"
ZIP_SHA256 = "e09150d1594aa9416fa27457a42b4d50b5d814e05471216bef95b9303544386b"
PREFIX = "Veyra-2.2.1-NVIDIA-win64-portable/versions/2.2.1/"
RUNTIME_MANIFEST = "runtime/experimental/release-runtime-manifest.json"
NGX_CONFIG = "runtime/config/ngx-local.json"
MODELS = (
    "runtime/experimental/nr-ampere/nvngx_dlssnr.dll",
    "runtime/experimental/nr-original/nvngx_dlssnr.dll",
)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def stage(archive, payload):
    if sha256(archive) != ZIP_SHA256:
        raise ValueError(f"Expected the NVIDIA portable ZIP from {RELEASE}")
    manifest_path = payload / RUNTIME_MANIFEST
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    if manifest["gpuPackage"].lower() != "nvidia":
        raise ValueError("Expected an NVIDIA staging directory")
    with zipfile.ZipFile(archive) as donor, tempfile.TemporaryDirectory(dir=payload) as temp:
        scratch = Path(temp)
        upstream = json.loads(donor.read(PREFIX + RUNTIME_MANIFEST).decode("utf-8-sig"))
        entries = {entry["path"]: entry for entry in upstream["files"]}
        package = json.loads(donor.read(PREFIX + "package-manifest.json").decode("utf-8-sig"))
        entries[NGX_CONFIG] = next(entry for entry in package["files"] if entry["path"] == NGX_CONFIG)
        staged = {}
        for relative in (*MODELS, NGX_CONFIG):
            target = scratch / relative
            target.parent.mkdir(parents=True)
            with donor.open(PREFIX + relative) as source, target.open("wb") as output:
                shutil.copyfileobj(source, output)
            if sha256(target) != entries[relative]["sha256"].lower():
                raise ValueError(f"NR file differs from release manifest: {relative}")
            staged[relative] = target

        manifest["files"] = [entry for entry in manifest["files"] if entry["path"] not in MODELS]
        manifest["files"].extend(entries[path] for path in MODELS)
        manifest["nrSourceRelease"] = RELEASE
        manifest["nrSourceArchiveSha256"] = ZIP_SHA256
        for index, relative in enumerate((RUNTIME_MANIFEST, "release-runtime-manifest.json")):
            target = scratch / f"manifest-{index}.json"
            target.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            staged[relative] = target
        for relative, source in staged.items():
            target = payload / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            source.replace(target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, help="Official Veyra 2.2.1 NVIDIA portable ZIP")
    parser.add_argument("payload", type=Path, help="Staged KBMouse versions/2.2.1 directory")
    args = parser.parse_args()
    stage(args.archive, args.payload)
