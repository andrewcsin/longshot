//! `schema.json`: the fake game's copy of the schema (`@longshot/mod-tools`), generate.py's `emit_json`.

use crate::json::J;
use crate::model::{Function, Schema};
use crate::paths;

fn json_fn(f: &Function) -> J {
    J::obj([
        ("name", J::from(f.name.as_str())),
        ("path", J::from(f.path.as_str())),
        ("permission", J::from(f.permission.as_str())),
        ("contexts", J::strs(&f.contexts)),
        ("feature", J::from(f.feature.clone())),
        (
            "params",
            J::Arr(
                f.params
                    .iter()
                    .map(|p| {
                        J::obj([
                            ("name", J::from(p.name.as_str())),
                            ("type", p.ty.to_json()),
                            ("variadic", J::from(p.variadic)),
                            ("structured", J::from(p.structured)),
                            ("record", J::from(p.record.clone())),
                            ("optional", J::from(p.optional)),
                        ])
                    })
                    .collect(),
            ),
        ),
        ("returns", f.returns.as_ref().map_or(J::Null, |r| r.ty.to_json())),
        ("async", J::from(f.is_async)),
        ("callback", J::from(f.callback)),
        ("subscribes", J::from(f.subscribes)),
        ("cache", if f.cache_frame { J::from("frame") } else { J::Null }),
        (
            "unknownName",
            f.unknown_name
                .as_ref()
                .map_or(J::Null, |u| J::obj([("list", J::from(u.list.as_str())), ("param", J::from(u.index))])),
        ),
        ("throws", J::strs(&f.throws)),
        ("interface", J::from(f.interface.clone())),
        ("handle", J::from(f.handle.clone())),
        ("method", J::from(f.method.clone())),
        ("dispose", J::from(f.dispose)),
    ])
}

/// `schema.json`, as generate.py's `emit_json` wrote it (`json.dumps(indent=1, ensure_ascii=False)` and a line end).
#[must_use]
#[allow(clippy::too_many_lines)]
pub fn schema_json(s: &Schema) -> String {
    let data = J::obj([
        ("generated", J::from(format!("{} from {}/*.toml; do not edit", paths::GENERATOR, paths::SCHEMA_DIR))),
        ("schemaSha256", J::from(s.hash.as_str())),
        ("version", J::from(s.version.as_str())),
        (
            "modules",
            J::Arr(
                s.modules
                    .iter()
                    .map(|m| {
                        J::obj([
                            ("name", J::from(m.name.as_str())),
                            ("namespace", J::from(m.ns.clone())),
                            ("reserved", J::from(m.reserved)),
                            ("js", J::from(m.js.is_some())),
                            ("source", J::from(m.js.clone())),
                        ])
                    })
                    .collect(),
            ),
        ),
        ("contexts", J::Arr(s.contexts.iter().map(|c| J::from(c.name.as_str())).collect())),
        ("threads", J::Arr(s.threads.iter().map(|t| J::from(t.name.as_str())).collect())),
        (
            "phases",
            J::Arr(
                s.phases
                    .iter()
                    .map(|p| J::obj([("name", J::from(p.name.as_str())), ("thread", J::from(p.thread.as_str()))]))
                    .collect(),
            ),
        ),
        (
            "errors",
            J::Arr(
                s.errors
                    .iter()
                    .map(|e| {
                        J::obj([
                            ("name", J::from(e.name.as_str())),
                            ("base", J::from(e.base)),
                            ("fields", J::Arr(e.fields.iter().map(|f| J::from(f.name.as_str())).collect())),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "value",
            s.value.as_ref().map_or(J::Null, |v| J::obj([("depth", J::from(v.depth)), ("bytes", J::from(v.bytes))])),
        ),
        (
            "permissions",
            J::Arr(
                s.permissions
                    .iter()
                    .map(|p| {
                        J::obj([
                            ("name", J::from(p.name.as_str())),
                            ("risk", J::from(p.risk.name())),
                            ("told", J::from(p.told.as_str())),
                            ("since", J::from(p.since.as_str())),
                            ("host", J::from(p.host.clone())),
                            ("system", J::from(p.system)),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "features",
            J::Arr(
                s.features
                    .iter()
                    .map(|f| J::obj([("name", J::from(f.name.as_str())), ("kind", J::from(f.kind.name()))]))
                    .collect(),
            ),
        ),
        (
            "units",
            J::Arr(
                s.units
                    .iter()
                    .map(|u| J::obj([("name", J::from(u.name.as_str())), ("of", J::from(u.of.name()))]))
                    .collect(),
            ),
        ),
        (
            "enums",
            J::Arr(
                s.enums
                    .iter()
                    .map(|e| {
                        J::obj([
                            ("name", J::from(e.name.as_str())),
                            ("values", J::Arr(e.values.iter().map(|v| J::from(v.name.as_str())).collect())),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "interfaces",
            J::Arr(
                s.interfaces
                    .iter()
                    .map(|it| {
                        J::obj([
                            ("name", J::from(it.name.as_str())),
                            ("functions", J::Arr(it.functions.iter().map(|f| J::from(f.name.as_str())).collect())),
                            ("bindings", J::strs(&it.bindings)),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "handles",
            J::Arr(
                s.handles
                    .iter()
                    .map(|h| {
                        J::obj([
                            ("name", J::from(h.name.as_str())),
                            ("release", J::from(h.release.clone())),
                            ("functions", J::Arr(h.functions.iter().map(json_fn).collect())),
                            (
                                "events",
                                J::Arr(
                                    h.events
                                        .iter()
                                        .map(|e| {
                                            J::obj([
                                                ("name", J::from(e.name.as_str())),
                                                ("path", J::from(e.path.as_str())),
                                                ("permission", J::from(e.permission.as_str())),
                                                ("phase", J::from(e.phase.as_str())),
                                                ("order", J::from(e.order)),
                                                ("payload", J::from(e.payload.as_str())),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                            (
                                "methods",
                                J::Arr(
                                    h.methods
                                        .iter()
                                        .map(|f| {
                                            J::obj([
                                                ("name", J::from(f.name.as_str())),
                                                ("path", J::from(f.path.as_str())),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                            ("dispose", J::from(h.dispose.clone())),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "records",
            J::Arr(
                s.records
                    .iter()
                    .map(|r| {
                        J::obj([
                            ("name", J::from(r.name.as_str())),
                            ("options", J::from(r.options)),
                            (
                                "fields",
                                J::Arr(
                                    r.fields
                                        .iter()
                                        .map(|f| {
                                            J::obj([
                                                ("name", J::from(f.name.as_str())),
                                                ("type", f.ty.to_json()),
                                                ("feature", J::from(f.feature.clone())),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "namespaces",
            J::Arr(
                s.namespaces
                    .iter()
                    .map(|n| {
                        J::obj([
                            ("name", J::from(n.name.as_str())),
                            ("module", J::from(n.module.as_str())),
                            ("parent", J::from(n.parent.clone())),
                            ("member", J::from(n.member.as_str())),
                            ("implements", J::from(n.implements.clone())),
                            (
                                "constants",
                                J::Arr(
                                    n.constants
                                        .iter()
                                        .map(|c| {
                                            J::obj([
                                                ("name", J::from(c.name.as_str())),
                                                ("path", J::from(c.path.as_str())),
                                                ("type", c.ty.to_json()),
                                                ("value", J::from(c.value.clone())),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                            ("functions", J::Arr(n.functions.iter().map(json_fn).collect())),
                            (
                                "filters",
                                J::Arr(
                                    n.filters
                                        .iter()
                                        .map(|x| {
                                            J::obj([
                                                ("name", J::from(x.name.as_str())),
                                                ("path", J::from(x.path.as_str())),
                                                ("permission", J::from(x.permission.as_str())),
                                                ("phase", J::from(x.phase.as_str())),
                                                ("order", J::from(x.order)),
                                                ("draft", J::from(x.draft.as_str())),
                                                ("readonly", J::strs(&x.readonly)),
                                                ("claim", J::from(x.claim.clone())),
                                                ("feature", J::from(x.feature.as_str())),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                            (
                                "events",
                                J::Arr(
                                    n.events
                                        .iter()
                                        .map(|e| {
                                            J::obj([
                                                ("name", J::from(e.name.as_str())),
                                                ("path", J::from(e.path.as_str())),
                                                ("permission", J::from(e.permission.as_str())),
                                                ("phase", J::from(e.phase.as_str())),
                                                ("order", J::from(e.order)),
                                                ("payload", J::from(e.payload.as_str())),
                                                ("feature", J::from(e.feature.clone())),
                                                ("scope", J::from(e.scope())),
                                                ("filter", J::from(e.filter.clone())),
                                                ("filterRequired", J::from(e.filter_required)),
                                            ])
                                        })
                                        .collect(),
                                ),
                            ),
                        ])
                    })
                    .collect(),
            ),
        ),
        (
            "writes",
            J::obj([
                (
                    "writable",
                    J::Arr(
                        s.writes
                            .writable
                            .iter()
                            .map(|k| {
                                J::obj([
                                    ("kind", J::from(k.kind.as_str())),
                                    ("min", J::from(k.min)),
                                    ("max", J::from(k.max)),
                                ])
                            })
                            .collect(),
                    ),
                ),
                ("deny", J::Arr(s.writes.deny.iter().map(|e| J::from(e.flag.as_str())).collect())),
                (
                    "ranges",
                    J::Arr(
                        s.writes
                            .ranges
                            .iter()
                            .map(|r| {
                                J::obj([
                                    ("flag", J::from(r.flag.as_str())),
                                    ("field", J::from(r.field.clone())),
                                    ("min", J::from(r.min)),
                                    ("max", J::from(r.max)),
                                    ("maxFlag", J::from(r.max_flag.clone())),
                                    ("maxField", J::from(r.max_field.clone())),
                                ])
                            })
                            .collect(),
                    ),
                ),
            ]),
        ),
    ]);
    data.pretty() + "\n"
}
