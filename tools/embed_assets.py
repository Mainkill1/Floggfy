"""Generate version resources and embed the renderer scripts and first-run INI."""
import json
from pathlib import Path
from tempfile import NamedTemporaryFile

root = Path(__file__).resolve().parents[1]
build = root / "build"
build.mkdir(exist_ok=True)
reorganizer_build = build / "reorganizer"
reorganizer_build.mkdir(exist_ok=True)


def write_header(target, declaration):
    # Standalone test runners can generate the same headers concurrently.
    with NamedTemporaryFile(dir=target.parent, mode="w", encoding="utf-8", newline="\n", delete=False) as out:
        out.write(declaration)
    Path(out.name).replace(target)


def write_version_header(source, target, macro, part_count):
    version = source.read_text(encoding="ascii").strip()
    base, prerelease, candidate = version.partition("-RC")
    parts = base.split(".")
    if (len(parts) != part_count or
            any(not part.isascii() or not part.isdecimal() or int(part) > 65535 for part in parts) or
            (prerelease and (not candidate.isascii() or not candidate.isdecimal() or not 1 <= int(candidate) <= 65535))):
        raise ValueError(f"{source.relative_to(root)} must contain {part_count} dot-separated version numbers (0 to 65535), optionally followed by -RC1 to -RC65535")
    resource_parts = parts + ["0"] * (4 - part_count)
    if prerelease:
        resource_parts[-1] = candidate
    resource_version = ",".join(resource_parts)
    write_header(target,
                 f'#define {macro} "{version}"\n'
                 f'#define {macro}_W L"{version}"\n'
                 f'#define {macro}_RESOURCE {resource_version}\n')


def embed_script(symbol, *sources):
    script = "\n".join((root / "native" / name).read_text(encoding="utf-8") for name in sources)
    write_header(build / f"{symbol}.h", f'static constexpr char {symbol}[]=u8R"FLOGGFY({script})FLOGGFY";\n')


write_version_header(root / "VERSION", build / "version_info.h", "FLOGGFY_VERSION", 3)
write_version_header(root / "native/reorganizer/VERSION", reorganizer_build / "version_info.h",
                     "FLOGGFY_REORGANIZER_VERSION", 2)
embed_script("metadata_script", "ui/marked_playlist_sort.js", "ui/marked_playlist.js", "ui/playlist_export.js", "media/artwork_collector.js", "media/metadata_collector.js")
embed_script("telemetry_script", "telemetry/telemetry_producers.js")
ini = (root / "SpotifyHistory.ini").read_text(encoding="ascii").replace("\n", "\r\n")
write_header(build / "default_ini.h", f"static constexpr char default_ini[]={json.dumps(ini)};\n")
