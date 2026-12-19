# PlatformIO pre-script: fetch cspot (Spotify Connect) once and prepare it for the ESPuino build.
#
# - clones feelfreelinux/cspot at a fixed commit into cspot/upstream (git-ignored)
# - applies the compatibility/stability patches from cspot/patches
#   (taken from audio-mini-esp32 by pjwasowicz, GPL-3.0: ESP-IDF 5.5, login5/keymaster client id,
#   Mercury/Spirc thread fixes, cspot PR #179)
# - copies the pre-generated nanopb sources (PlatformIO does not run CMake custom commands)
#
# Only runs for environments that define SPOTIFY_ENABLE, which also get the extra ESP-IDF defaults
# from cspot/spotify.sdkconfig. A finished checkout is marked with
# cspot/upstream/.espuino-ready and left alone afterwards; delete cspot/upstream to redo it.

Import("env")  # noqa: F821  (provided by PlatformIO)

import os
import shutil
import stat
import subprocess
from pathlib import Path

CSPOT_URL = "https://github.com/feelfreelinux/cspot.git"
CSPOT_COMMIT = "1b07a9c"

# (directory inside the checkout in which "git apply" runs, patch file)
PATCHES = [
	("cspot", "cspot-login-mac.patch"),
	("cspot", "cspot-mercury-stabilnosc.patch"),
	("cspot", "cspot-klucz-audio.patch"),
	("cspot", "cspot-login5.patch"),
	("cspot", "cspot-ping.patch"),
	("cspot", "cspot-watki.patch"),
	("cspot/bell", "bell-civetweb-threads.patch"),
	("cspot/bell", "bell-bufor-audio.patch"),
	("cspot/bell", "bell-http-accept.patch"),
	("cspot", "cspot-protobuf-pregenerated.patch"),
]


def spotify_enabled():
	flags = env.GetProjectOption("build_flags", "")  # noqa: F821
	if isinstance(flags, (list, tuple)):
		flags = " ".join(flags)
	return "-DSPOTIFY_ENABLE" in flags


def git(*args, cwd):
	# keep LF line endings, otherwise the patches do not apply on Windows
	subprocess.run(["git", "-c", "core.autocrlf=false", *args], cwd=cwd, check=True)


def prepare():
	root = Path(env.subst("$PROJECT_DIR")) / "cspot"  # noqa: F821
	upstream = root / "upstream"
	marker = upstream / ".espuino-ready"
	if marker.exists():
		return

	print("cspot: preparing Spotify Connect sources (one-time) ...")
	if upstream.exists():
		# git marks its object files read-only, which rmtree cannot delete on Windows
		shutil.rmtree(upstream, onerror=lambda func, path, _: (os.chmod(path, stat.S_IWRITE), func(path)))
	git("clone", CSPOT_URL, str(upstream), cwd=root)
	git("checkout", CSPOT_COMMIT, cwd=upstream)
	git("submodule", "update", "--init", "--recursive", cwd=upstream)

	for subdir, patch in PATCHES:
		git("apply", "--whitespace=nowarn", str(root / "patches" / patch), cwd=upstream / subdir)
		print(f"cspot: applied {patch}")

	# nanopb sources: protobuf_gen/ is used by the patched CMakeLists, include/protobuf by the sources
	gen_src = root / "protobuf_gen" / "protobuf"
	shutil.copytree(gen_src, upstream / "cspot" / "protobuf_gen" / "protobuf", dirs_exist_ok=True)
	inc = upstream / "cspot" / "include" / "protobuf"
	inc.mkdir(parents=True, exist_ok=True)
	for header in gen_src.glob("*.pb.h"):
		shutil.copy2(header, inc / header.name)

	marker.write_text(CSPOT_COMMIT + "\n")
	print("cspot: ready")


def apply_sdkconfig_defaults():
	# ESP-IDF takes the list of defaults files from SDKCONFIG_DEFAULTS. The Spotify options live in
	# their own file so that environments without Spotify (and boards without PSRAM) stay untouched.
	project = Path(env.subst("$PROJECT_DIR"))  # noqa: F821
	extra = project / "cspot" / "spotify.sdkconfig"
	os.environ["ESPUINO_SPOTIFY"] = "1"  # read by components/spotify/CMakeLists.txt
	os.environ["SDKCONFIG_DEFAULTS"] = ";".join(
		str(p).replace("\\", "/") for p in (project / "sdkconfig.defaults", extra))
	# the generated sdkconfig.<env> only picks up new defaults when it is created, so recreate it
	# whenever the Spotify defaults changed (updateSdkConfig.py does the same for sdkconfig.defaults)
	generated = project / ("sdkconfig." + env.subst("$PIOENV"))  # noqa: F821
	if generated.is_file() and generated.stat().st_mtime < extra.stat().st_mtime:
		generated.unlink()


if spotify_enabled():
	prepare()
	apply_sdkconfig_defaults()
