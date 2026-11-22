"""What a build of host/mods.c links beside it, for the checks that build it over made-up folders (tests/test_mods_*.py,
tests/test_fs_links.py): one list, so a file the mods' code gains is named once.

HOST: files of host/ that include hos.h, copied beside host/mods.c and the check's own hos.h (its hos_log and clock).
copy_host also writes tests/modrt_stub.py's stand-ins for the script runtime (host/modapi/) and the texture packs' start,
which mods.c calls, as modrt_stub.c beside them: a game in which nothing is a manifest mod.
PURE: files of host/ that need nothing of the game's runtime, compiled from where they are.
ARCHIVE: the package reader host/mods.c opens a packed mod with (host/mod_archive.c) and the miniz it reads over
(third_party/miniz): archive() copies them beside the check's sources, miniz.h with the flags nx2/build.py builds it by, so
a check's own flags (-I host/posix, its warnings) compile them as they are. copy_host copies them too.
CUT: where a pasted copy of a HOST file starts (after its includes), for a check that pastes the sources into one file of its
own (tests/test_mods_sizes.py), with the headers HEADERS before them.

    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    import mods_build
"""
HOST = ("romfs_layers.c", "modcache.c", "romfs_merge.c")
PURE = ("byml.c", "mod_patch.c", "mod_text.c", "mod_evfl.c", "mod_content_pack.c", "mod_watch.c", "mod_ainb.c", "mod_ainb_model.c", "mod_ainb_add.c", "mod_json.c",
        "mods_trust.c")
CUT = {"romfs_layers.c": "/* ---- the layers", "modcache.c": "/* ---- the cache's folder",
       "romfs_merge.c": "/* ---- the parts the mods ship"}
HEADERS = ("romfs_layers.h", "modcache.h", "romfs_merge.h", "restbl.h", "byml.h", "mod_patch.h", "mod_text.h", "mod_evfl.h", "mod_content.h",
           "mod_archive.h", "mod_watch.h", "mod_ainb.h", "mod_ainb_add.h")
ARCHIVE = (("host", "mod_archive.c"), ("third_party/miniz", "miniz.c"))
MINIZ_FLAGS = ("MINIZ_NO_ARCHIVE_WRITING_APIS", "MINIZ_NO_DEFLATE_APIS", "MINIZ_NO_ZLIB_APIS", "MINIZ_NO_STDIO", "MINIZ_NO_TIME")


def archive(host, src):
    """the ARCHIVE files (host/mod_archive.c from host, the host/ folder; miniz.c from the repository's third_party/miniz)
    copied into the folder src, with miniz.h, which both find beside them, defining MINIZ_FLAGS first; their paths there"""
    root = host.parent
    head = "".join("#ifndef %s\n#define %s\n#endif\n" % (f, f) for f in MINIZ_FLAGS)
    (src / "miniz.h").write_text(head + (root / "third_party/miniz/miniz.h").read_text(encoding="utf-8"), encoding="utf-8")
    out = []
    for folder, f in ARCHIVE:
        (src / f).write_bytes((root / folder / f).read_bytes())
        out.append(str(src / f))
    return out


def copy_host(host, src):
    """the HOST files of host (the host/ folder) copied into the folder src (beside mods.c and the check's hos.h), and the
    script runtime's stand-ins (modrt_stub.c), and the ARCHIVE files (archive); their paths there"""
    from modrt_stub import MODRT_STUBS
    out = []
    for f in HOST:
        (src / f).write_bytes((host / f).read_bytes())
        out.append(str(src / f))
    (src / "modrt_stub.c").write_text(MODRT_STUBS, encoding="utf-8")
    out.append(str(src / "modrt_stub.c"))
    return out + archive(host, src)


def pure(host):
    """the PURE files' paths"""
    return [str(host / f) for f in PURE]


def pasted(host):
    """the HOST files' text from their CUT on, with #include lines for HEADERS before: for one file of a check's own"""
    text = "".join('#include "%s"\n' % h for h in HEADERS)
    for f in HOST:
        whole = (host / f).read_text(encoding="utf-8")
        text += whole[whole.index(CUT[f]):] + "\n"
    return text


def write_lists(list_path, entries):
    """mods.json at list_path with entries (dicts), each one's "accepted" moved into the trust file beside it
    (host/mods_trust.h: mods.json's is mods-trust.json, x.json's x-trust.json), where the game and the build read a mod's
    acceptance: one in mods.json is none"""
    import json
    import os
    list_path = str(list_path)
    head = list_path[:-5] if list_path.endswith(".json") else list_path
    with open(list_path, "w", encoding="utf-8") as f:
        json.dump({"mods": [{k: v for k, v in e.items() if k != "accepted"} for e in entries]}, f)
    with open(head + "-trust.json", "w", encoding="utf-8") as f:
        json.dump({"mods": [{"id": e["id"], "accepted": e["accepted"]} for e in entries if "accepted" in e]}, f)
    return os.path.abspath(head + "-trust.json")
