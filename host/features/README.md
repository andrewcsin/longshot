# Feature modules

The engine's features, one folder each: the feature's host code and `feature.toml`, the manifest of what it hooks.
How to write one, the hook sites they attach to (`nx2/sites/`) and the audit that keeps them from conflicting:
[docs/development.md, Feature modules](../../docs/development.md#feature-modules).

`python -I nx2/features.py audit` checks them and prints the hook map.
