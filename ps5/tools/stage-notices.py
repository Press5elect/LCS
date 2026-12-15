#!/usr/bin/env python3
"""PS5_GTALCS - the notices a title folder carries: LEGAL.txt and licenses/.

    stage-notices.py APP_DIR VULKAN_DIR MESA_DIR
    stage-notices.py --check APP_DIR

Called by ps5/tools/link-title.sh after it packages the title. It writes, beside eboot.bin:

  LEGAL.txt                 what the title is, that it holds no game files, its licence and the
                            attribution its NOTICE requires
  licenses/README.txt       every part: its licence, copyright and source (with the revision)
  licenses/components.json  the same parts as data
  licenses/<part>/...       the licence texts each part requires

--check refuses a folder whose notices are missing, name a part with uncommitted changes, or
lack the attribution "PS5_GTALCS by Press5elect", that holds anything but the title's own files, or
whose eboot.bin carries recompiled game code (a release runs it).

Based on PS5_VulkanTemplate's ps5/tools/stage-notices.py (Copyright (C) 2026 Mihawk, MIT).
Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
"""
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

PS5 = Path(__file__).resolve().parent.parent
ROOT = PS5.parent
ATTRIBUTION = "PS5_GTALCS by Press5elect"


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, check=True).stdout.strip()


def revision(repo, ignore=()):
    """HEAD, the remote, and whether tracked files differ from HEAD (paths in ignore aside)."""
    rev = git(repo, "rev-parse", "HEAD")
    changed = [line[3:] for line in git(repo, "status", "--porcelain", "--untracked-files=no").splitlines()]
    dirty = any(not any(c.startswith(i) for i in ignore) for c in changed)
    try:
        remote = git(repo, "remote", "get-url", "origin")
    except subprocess.CalledProcessError:
        remote = "(no remote)"
    return rev, dirty, remote.removesuffix(".git")


def copy(src, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    if Path(src).is_dir():
        shutil.copytree(src, dest, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dest)


LEGAL = """PS5_GTALCS - legal use
======================

{attribution}.

PS5_GTALCS is a loader: it runs the Android release of a game, from the APK and OBB files the
player supplies from their own copy, or its iOS release, from the IPA the player supplies from their
own copy. No game files are part of it: nothing from the game is in this folder, in its source or in
its build. Use it only with a game you own, and don't share the game's
files.

PS5_GTALCS is free software under the GNU General Public License, version 3 or later, with the
additional attribution terms of its NOTICE (GPL-3.0 section 7(b)): anyone who conveys it, or a
work based on it, whole or in part, however made (including by an AI system or other automated
tool), keeps the attribution "{attribution}" in its source notices and in the legal notices
of its binaries. Its source, and the source of every part below, is offered with it: every part,
its licence and its source are listed in licenses/README.txt.

PlayStation and PS5 are trademarks of Sony Interactive Entertainment Inc. This is unofficial
homebrew, not made, approved or supported by Sony Interactive Entertainment or by the game's
publisher.
"""


def stage(app, vulkan, mesa_dir):
    out = app / "licenses"
    if out.exists():
        shutil.rmtree(out)
    parts = []

    # The title: the loader, its HLE, the console layer
    rev, dirty, remote = revision(ROOT)
    copy(ROOT / "LICENSE", out / "title/GPL-3.0.txt")
    copy(ROOT / "NOTICE", out / "title/NOTICE")
    parts.append(dict(
        id="title", name="PS5_GTALCS: the loader of the game's Android (APK and OBB) or iOS (IPA) release, its HLE of "
                         "the game's imports, and the console layer "
                         "(ps5/src/platform.c from PS5_VulkanTemplate)",
        licence="GPL-3.0-or-later with the NOTICE's attribution terms; ps5/src/platform.c and platform.h MIT",
        copyright=["Copyright (C) 2026 Press5elect", "platform.c: Copyright (C) 2026 Mihawk"],
        artifacts=["eboot.bin"], texts="licenses/title/",
        source=dict(remote=remote, revision=rev, dirty=dirty,
                    note="the Mesa changes are ps5/patches/mesa/; Dynarmic's and OpenAL Soft's ps5/patches/<name>/")))

    # The libraries tools/fetch-deps.sh fetches (their patches are recorded, so not counted as dirty)
    dyn = ROOT / "vendor/dynarmic"
    copy(dyn / "LICENSE.txt", out / "dynarmic/LICENSE.txt")
    for ext, name in [("fmt", "LICENSE"), ("mcl", "LICENSE"), ("robin-map", "LICENSE"), ("xbyak", "COPYRIGHT"),
                      ("zycore", "LICENSE"), ("zydis", "LICENSE")]:
        copy(dyn / "externals" / ext / name, out / f"dynarmic/externals/{ext}-{name}")
    rev, _, remote = revision(dyn)
    parts.append(dict(
        id="dynarmic", name="Dynarmic, the ARM JIT, with its bundled fmt, mcl, robin-map, xbyak, Zycore and Zydis",
        licence="0BSD; fmt MIT; mcl MIT; robin-map MIT; xbyak BSD-3-Clause; Zycore MIT; Zydis MIT",
        copyright=["Copyright (C) 2017 merryhime and the Dynarmic contributors", "the externals: their authors (texts)"],
        artifacts=["eboot.bin"], texts="licenses/dynarmic/",
        source=dict(remote=remote, revision=rev, dirty=False, patches="ps5/patches/dynarmic/")))

    al = ROOT / "vendor/openal-soft"
    copy(al / "COPYING", out / "openal-soft/COPYING")
    copy(al / "LICENSE-pffft", out / "openal-soft/LICENSE-pffft")
    rev, _, remote = revision(al)
    parts.append(dict(
        id="openal-soft", name="OpenAL Soft, the game's audio, mixed in the title",
        licence="LGPL-2.0-or-later (conveyed here under the GPL-3.0-or-later the title is under); pffft BSD-like",
        copyright=["Copyright (C) Chris Robinson and the OpenAL Soft contributors"],
        artifacts=["eboot.bin"], texts="licenses/openal-soft/",
        source=dict(remote=remote, revision=rev, dirty=False, patches="ps5/patches/openal-soft/")))

    # libmpg123: the iOS game's MP3 decoding (src/ios/mpg123_64.cpp), from the release tarball
    # tools/fetch-deps.sh checks against its SHA-256
    param = app / "sce_sys/param.json"
    if param.exists() and json.loads(param.read_text()).get("titleId") == "PPSA99253":
        mp = ROOT / "vendor/mpg123"
        copy(mp / "COPYING", out / "mpg123/COPYING")
        copy(mp / "AUTHORS", out / "mpg123/AUTHORS")
        stamp = (mp / ".sha256").read_text().split()[0] if (mp / ".sha256").exists() else "(unverified)"
        version = re.search(r"^PACKAGE_VERSION='([^']+)'", (mp / "configure").read_text(), re.M)
        version = version.group(1) if version else "unknown"
        parts.append(dict(
            id="mpg123", name="libmpg123, the iOS game's MP3 decoding",
            licence="LGPL-2.1-or-later (conveyed here under the GPL-3.0-or-later the title is under)",
            copyright=["Copyright (c) 1995-2020 by Michael Hipp and others (the mpg123 project; AUTHORS)"],
            artifacts=["eboot.bin"], texts="licenses/mpg123/",
            source=dict(remote=f"https://www.mpg123.de/download/mpg123-{version}.tar.bz2",
                        revision=f"{version}, SHA-256 {stamp}", dirty=False)))

    # RTE: the texture upscaling (texture_upscale=, src/gfx/rte_zink.cpp), with the trained models and
    # shaders it carries (its NOTICE lists them; their licences are in its licenses/)
    rt = ROOT / "vendor/rte"
    copy(rt / "LICENSE", out / "rte/LICENSE")
    copy(rt / "NOTICE", out / "rte/NOTICE")
    copy(rt / "PROVENANCE.md", out / "rte/PROVENANCE.md")
    for lic in sorted((rt / "licenses").glob("*.txt")):
        copy(lic, out / f"rte/{lic.name}")
    copy(rt / "tests/xbrz/License.txt", out / "rte/xBRZ-License.txt")
    rev, _, remote = revision(rt)
    parts.append(dict(
        id="rte", name="RTE by Press5elect (Runtime Texture Enhancement, with parts from OGBox by Press5elect), "
                       "the texture upscaling (texture_upscale=)",
        licence="GPL-3.0-or-later with the attribution terms in its NOTICE (keep \"RTE by Press5elect\" and, for "
                "the parts from OGBox, \"OGBox by Press5elect\"); AMD FidelityFX FSR1 MIT; FSRCNN_Tensorflow's "
                "models Apache-2.0; Real-ESRGAN's model BSD-3-Clause; xBRZ GPL-3.0",
        copyright=["Copyright (C) 2026 Press5elect", "Copyright (c) 2021 Advanced Micro Devices, Inc.",
                   "FSRCNN_Tensorflow: Saafke", "Copyright (c) 2021, Xintao Wang", "xBRZ: Copyright (C) Zenju"],
        artifacts=["eboot.bin"], texts="licenses/rte/",
        source=dict(remote=remote, revision=rev, dirty=False)))

    # the Vulkan renderer (renderer=vulkan, src/gfx/vk): glslang compiles the game's shaders, VMA
    # holds its memory
    gs = ROOT / "vendor/glslang"
    copy(gs / "LICENSE.txt", out / "glslang/LICENSE.txt")
    for lic in sorted((gs / "LICENSES").glob("*.txt")):
        copy(lic, out / f"glslang/LICENSES/{lic.name}")
    rev, _, remote = revision(gs)
    parts.append(dict(
        id="glslang", name="glslang, the Vulkan renderer's shader compiler (renderer=vulkan)",
        licence="BSD-3-Clause; BSD-2-Clause; MIT; Apache-2.0; GPL-3.0-or-later with the Bison exception (LICENSE.txt)",
        copyright=["Copyright (C) 2002-2005 3Dlabs Inc. Ltd.", "Copyright (C) 2012-2016 LunarG, Inc.",
                   "Copyright (C) 2013-2016 Google, Inc.", "Copyright (C) 2014-2020 The Khronos Group Inc.",
                   "and the other glslang contributors (LICENSE.txt)"],
        artifacts=["eboot.bin"], texts="licenses/glslang/",
        source=dict(remote=remote, revision=rev, dirty=False)))
    vm = ROOT / "vendor/vma"
    copy(vm / "LICENSE.txt", out / "vma/LICENSE.txt")
    rev, _, remote = revision(vm)
    parts.append(dict(
        id="vma", name="Vulkan Memory Allocator, the Vulkan renderer's memory (renderer=vulkan)", licence="MIT",
        copyright=["Copyright (c) 2017-2026 Advanced Micro Devices, Inc."],
        artifacts=["eboot.bin"], texts="licenses/vma/", source=dict(remote=remote, revision=rev, dirty=False)))

    mz = ROOT / "vendor/miniz"
    copy(mz / "LICENSE", out / "miniz/LICENSE")
    rev, _, remote = revision(mz)
    parts.append(dict(
        id="miniz", name="miniz, the APK reader", licence="MIT",
        copyright=["Copyright 2013-2014 RAD Game Tools and Valve Software", "Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC"],
        artifacts=["eboot.bin"], texts="licenses/miniz/", source=dict(remote=remote, revision=rev, dirty=False)))

    # SMAA: its shader and lookup textures, kept in src/gfx/smaa/ as published
    copy(ROOT / "src/gfx/smaa/LICENSE.txt", out / "smaa/LICENSE.txt")
    parts.append(dict(
        id="smaa", name="SMAA, the anti-aliasing filter (smaa=1)", licence="MIT",
        copyright=["Copyright (C) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez"],
        artifacts=["eboot.bin"], texts="licenses/smaa/",
        source=dict(remote="https://github.com/iryoku/smaa", revision="71c806a838bdd7d517df19192a20f0c61b3ca29d", dirty=False,
                    copy="src/gfx/smaa/")))

    # Mesa: RADV, Zink, the GL state tracker and ps5gl, from PS5_Mesa at its pin plus ps5/patches/mesa
    provenance = (mesa_dir / "PROVENANCE.txt").read_text() if (mesa_dir / "PROVENANCE.txt").exists() else ""
    m = re.search(r"^revision: ([0-9a-f]{40})", provenance, re.M)
    mesa_rev = m.group(1) if m else None
    src = ROOT / ".deps/work/mesa-src"
    if not (src / "docs/license.rst").exists():
        src = ROOT.parent / "PS5_Mesa"
    copy(src / "docs/license.rst", out / "mesa/Mesa-license.rst")
    copy(src / "licenses", out / "mesa/licenses")
    parts.append(dict(
        id="mesa", name="Mesa: RADV (Vulkan, with ACO and NIR), Zink and the OpenGL ES state tracker, with ps5gl, "
                        "from the PS5_Mesa fork with this title's patches",
        licence="MIT, with other licences stated per file (licenses/mesa/Mesa-license.rst)",
        copyright=["Copyright the Mesa contributors (per-file notices in the source)",
                   "ps5gl and the Zink display surfaces: Copyright (C) 2026 Press5elect (MIT)"],
        artifacts=["eboot.bin"], texts="licenses/mesa/",
        source=dict(remote="https://github.com/mihawk-99/PS5_Mesa", revision=mesa_rev or "(see PROVENANCE)",
                    dirty=mesa_rev is None, patches="ps5/patches/mesa/")))

    # The payload SDK fork: its platform layer and headers (this title's pin, tools/setup-sdk.sh)
    sdk = ROOT.parent / "PS5_PayloadSDK"
    sdk_rev = re.search(r"^sdk_revision=([0-9a-f]{40})", (PS5 / "tools/setup-sdk.sh").read_text(), re.M).group(1)
    for path, dest in [("LICENSE", "GPL-3.0.txt"), ("platform/src/regex/COPYRIGHT.musl", "musl-regex-COPYRIGHT.txt"),
                       ("platform/src/dlmalloc/SOURCE", "dlmalloc-SOURCE.txt")]:
        data = subprocess.run(["git", "-C", str(sdk), "show", f"{sdk_rev}:{path}"], capture_output=True, check=True).stdout
        (out / "platform").mkdir(parents=True, exist_ok=True)
        (out / "platform" / dest).write_bytes(data)
    parts.append(dict(
        id="platform", name="the PS5 platform layer (libps5platform.a) and the SDK headers, from the payload SDK fork, "
                            "with musl's regex and dlmalloc",
        licence="GPL-3.0-or-later; musl's regex MIT; dlmalloc public domain",
        copyright=["Copyright (C) John Törnblom and the ps5-payload-dev contributors", "Copyright (C) 2026 Mihawk"],
        artifacts=["eboot.bin"], texts="licenses/platform/",
        source=dict(remote="https://github.com/mihawk-99/PS5_PayloadSDK", revision=sdk_rev, dirty=False)))

    # PS5_Vulkan: the RADV link recipe, the CRT, the AGC import stubs, libc.prx
    vrev, vdirty, vremote = revision(vulkan)
    copy(vulkan / "LICENSE", out / "ps5-vulkan/GPL-3.0.txt")
    parts.append(dict(
        id="ps5-vulkan", name="PS5_Vulkan: the RADV link recipe, the C runtime start-up, the AGC import stubs and "
                              "sce_module/libc.prx",
        licence="GPL-3.0-or-later", copyright=["Copyright (C) 2026 Mihawk"],
        artifacts=["eboot.bin", "sce_module/libc.prx"], texts="licenses/ps5-vulkan/",
        source=dict(remote=vremote, revision=vrev, dirty=vdirty)))

    # The LLVM runtime the SDK links in (the LLVM licence text, from the host's LLVM)
    for candidate in [ROOT.parent / "PS5_LLVM/llvm/LICENSE.TXT", Path("/usr/lib/llvm-20/build/utils/lit/LICENSE.TXT")]:
        if candidate.exists():
            copy(candidate, out / "llvm-runtime/LICENSE.TXT")
            break
    parts.append(dict(
        id="llvm-runtime", name="LLVM libc++, libc++abi, libunwind and compiler-rt builtins (linked into eboot.bin)",
        licence="Apache-2.0 WITH LLVM-exception",
        copyright=["Copyright (c) 2003-2026 University of Illinois at Urbana-Champaign and the LLVM project contributors"],
        artifacts=["eboot.bin"], texts="licenses/llvm-runtime/",
        source=dict(remote="https://github.com/ps5-payload-dev/sdk/releases/tag/v0.42",
                    revision="ps5-payload-dev SDK v0.42 release archives", dirty=False)))

    (out / "components.json").write_text(json.dumps(parts, indent=1, ensure_ascii=False) + "\n")
    legal = LEGAL.format(attribution=ATTRIBUTION)
    (app / "LEGAL.txt").write_text(legal)
    lines = [legal, "", "The parts of this title", "=======================", ""]
    for p in parts:
        s = p["source"]
        lines += [p["name"], f'  licence:   {p["licence"]}', f'  copyright: {"; ".join(p["copyright"])}',
                  f'  in:        {", ".join(p["artifacts"])}', f'  texts:     {p["texts"]}',
                  f'  source:    {s["remote"]} at {s["revision"]}' + (f' (+ {s["patches"]})' if s.get("patches") else ""), ""]
    (out / "README.txt").write_text("\n".join(lines) + "\n")
    dirty = [p["id"] for p in parts if p["source"].get("dirty")]
    print(f"==> notices: LEGAL.txt, licenses/ ({len(parts)} parts{'; dirty: ' + ', '.join(dirty) if dirty else ''})")


# What a title folder may hold: nothing else goes into a release (a game/ folder, the game's files,
# saves, logs). licenses/ is the notices stage() writes.
TITLE_FILES = {"eboot.bin", "LEGAL.txt", "README.md", "BUILD.txt", "sce_sys/param.json", "sce_sys/icon0.png",
               "sce_sys/pic0.dds", "sce_sys/pic1.dds", "sce_sys/snd0.at9", "sce_module/libc.prx"}
# The marker src/ios/recomp/runtime.cpp carries only in a build with recompiled game code
RECOMP_MARKERS = [b"LCS_RECOMP_PRIVATE_BUILD", b"functions run as recompiled code"]


def only_title_files(app):
    problems = []
    for f in sorted(app.rglob("*")):
        rel = f.relative_to(app).as_posix()
        if f.is_symlink():
            problems.append(f"{rel}: a link, not the title's own file")
        elif f.is_dir():
            if rel not in ("sce_sys", "sce_module", "licenses") and not rel.startswith("licenses/"):
                problems.append(f"{rel}/: not the title's (only eboot.bin, sce_sys/, sce_module/, licenses/, "
                                "LEGAL.txt, README.md and BUILD.txt go into a release)")
        elif rel not in TITLE_FILES and not rel.startswith("licenses/"):
            problems.append(f"{rel}: not the title's (only eboot.bin, sce_sys/, sce_module/, licenses/, LEGAL.txt, "
                            "README.md and BUILD.txt go into a release)")
    return problems


def recompiled_code(app):
    """A build with recompiled game code (tools/recomp64, LCS_RECOMP_DIR) is private: never published."""
    problems = []
    cache = ROOT / "build/ps5/CMakeCache.txt"
    if cache.exists():
        m = re.search(r"^LCS_RECOMP_DIR:PATH=(.*)$", cache.read_text(errors="replace"), re.M)
        if m and m.group(1).strip():
            problems.append(f"build/ps5 is configured with recompiled game code (LCS_RECOMP_DIR={m.group(1).strip()}): "
                            "a private build, never published")
    eboot = app / "eboot.bin"
    if eboot.exists():
        data = eboot.read_bytes()
        if any(mk in data for mk in RECOMP_MARKERS):
            problems.append("eboot.bin holds recompiled game code: a private build, never published")
    build = app / "BUILD.txt"
    if build.exists() and re.search(r"^recompiled game code: linked", build.read_text(errors="replace"), re.M):
        problems.append("BUILD.txt says recompiled game code is linked: a private build, never published")
    return problems


def check(app):
    problems = []
    legal = app / "LEGAL.txt"
    comps = app / "licenses/components.json"
    if not legal.exists() or ATTRIBUTION not in legal.read_text():
        problems.append(f"LEGAL.txt is missing or lacks \"{ATTRIBUTION}\"")
    if not comps.exists():
        problems.append("licenses/components.json is missing")
    else:
        for p in json.loads(comps.read_text()):
            if p["source"].get("dirty"):
                problems.append(f'{p["id"]}: built from uncommitted changes')
            if not any((app / p["texts"]).rglob("*")):
                problems.append(f'{p["id"]}: no licence text in {p["texts"]}')
    for name in ["eboot.bin", "sce_sys/param.json", "sce_module/libc.prx"]:
        if not (app / name).exists():
            problems.append(f"{name} is missing")
    problems += only_title_files(app)
    problems += recompiled_code(app)
    for p in problems:
        print(f"stage-notices --check: {p}", file=sys.stderr)
    if not problems:
        print(f"==> notices check: {app} is ready")
    return 1 if problems else 0


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--check":
        sys.exit(check(Path(sys.argv[2])))
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    stage(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
