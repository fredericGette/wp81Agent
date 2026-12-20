"""Prepares an .appx for the wp81Agent install command.

TH.exe (the only deployment path for unsigned packages on the phone, see "install" in the wp81Agent README) refuses a package
whose version isn't higher than the installed one. This repacks the package with the version
  <major>.<minor>.<days since 2020-01-01>.<minute of the day, UTC>
(always increasing, each part below 65536) and prints "<identity name> <new version>".

Usage: appx-prepare.py <in.appx> <out.appx>
The package is repacked unsigned with makeappx.py (wp81LlvmDxTest), like every LLVM-built wp81 package.
"""
import datetime
import os
import re
import subprocess
import sys
import tempfile
import zipfile

MAKEAPPX = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "wp81LlvmDxTest", "wp81LlvmDxTest", "tools", "makeappx.py")
REGENERATED = {"AppxManifest.xml", "AppxBlockMap.xml", "[Content_Types].xml", "AppxSignature.p7x", "AppxMetadata/CodeIntegrity.cat"}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    now = datetime.datetime.now(datetime.timezone.utc)
    build = (now.date() - datetime.date(2020, 1, 1)).days
    revision = now.hour * 60 + now.minute
    with tempfile.TemporaryDirectory() as tmp:
        files = []
        with zipfile.ZipFile(src) as z:
            for info in z.infolist():
                name = info.filename
                if name.endswith("/") or name in REGENERATED:
                    continue
                path = os.path.join(tmp, "payload", *name.split("/"))
                if not os.path.abspath(path).startswith(os.path.join(os.path.abspath(tmp), "payload")):
                    sys.exit("unsafe path in package: " + name)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as f:
                    f.write(z.read(info))
                files.append("%s=%s" % (name, path))
            manifest = z.read("AppxManifest.xml").decode("utf-8")
        identity = re.search(r"<Identity\b[^>]*>", manifest, re.S)
        if not identity:
            sys.exit("no <Identity> in AppxManifest.xml")
        tag = identity.group(0)
        name = re.search(r'\bName="([^"]+)"', tag).group(1)
        version = re.search(r'\bVersion="(\d+)\.(\d+)\.\d+\.\d+"', tag)
        new_version = "%s.%s.%d.%d" % (version.group(1), version.group(2), build, revision)
        new_tag = re.sub(r'\bVersion="[^"]+"', 'Version="%s"' % new_version, tag)
        manifest = manifest.replace(tag, new_tag)
        manifest_path = os.path.join(tmp, "AppxManifest.xml")
        with open(manifest_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(manifest)
        r = subprocess.run([sys.executable, "-I", MAKEAPPX, "--manifest", manifest_path, "--out", out] + files,
                           capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit("makeappx.py failed:\n" + r.stdout + r.stderr)
    print(name, new_version)


if __name__ == "__main__":
    main()
