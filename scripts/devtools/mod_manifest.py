"""A mod folder's manifest, as the game reads it: mod.toml (preferred) or mod.json (still taken), exactly one of them
(the Rust crate mod-manifest, game/crates/mod-manifest). A mod.toml reads into the same value as its mod.json twin.

The scripts and the checks read every manifest through here, so a mod's folder may hold either file."""

import json
import os
import tomllib

NAMES = ("mod.toml", "mod.json")


def path(folder):
    """The manifest file of `folder`, None when it has none; ValueError naming both when both are there."""
    found = [os.path.join(folder, n) for n in NAMES if os.path.isfile(os.path.join(folder, n))]
    if len(found) > 1:
        raise ValueError("%s and %s are both there: a mod has one manifest, mod.toml or mod.json; remove one" % tuple(found))
    return found[0] if found else None


def has(folder):
    """Whether `folder` holds a manifest file (either; both too, which reading it refuses)."""
    return any(os.path.isfile(os.path.join(folder, n)) for n in NAMES)


def loads(name, text):
    """The value of a manifest's text, `name` its file's name (mod.toml or mod.json)."""
    if text.startswith("﻿"):
        text = text[1:]
    return tomllib.loads(text) if name.endswith(".toml") else json.loads(text)


def read(folder):
    """The value of `folder`'s manifest; FileNotFoundError when it has none."""
    p = path(folder)
    if p is None:
        raise FileNotFoundError("%s: no mod.toml or mod.json" % folder)
    with open(p, encoding="utf-8") as f:
        return loads(p, f.read())


def folders(root):
    """The folders directly in `root` holding a manifest, sorted by name."""
    if not os.path.isdir(root):
        return []
    return [os.path.join(root, n) for n in sorted(os.listdir(root)) if has(os.path.join(root, n))]
