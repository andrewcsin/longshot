//! The port's groups (`RX_VK_ENGINE_PARTS`): which of the merged ported parts run.
//!
//! A group is the closed unit of a data-model change: its producers and every consumer, on or off together (half a
//! group never runs). `RX_VK_ENGINE_PARTS` lists the groups to run, comma-separated; unset or empty, every group of
//! [`GROUPS`]. Bisecting a regression is turning groups off.

/// Every group, in the order the port merged them: E1 adds `"compute"`.
pub const GROUPS: &[&str] = &["compute"];

const _: () = assert!(GROUPS.len() <= 64, "Parts holds a bit a group");

/// The groups that run: bit `i`, [`GROUPS`]`[i]`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Parts(u64);

impl Parts {
    /// `RX_VK_ENGINE_PARTS`' value: `None` or `""`, every group; else the groups it names, and a name of no group
    /// said once in the log (`engine: unknown group <name>`) and passed over.
    #[must_use]
    pub fn parse(v: Option<&str>) -> Parts {
        Self::parse_in(v, GROUPS)
    }

    /// [`Parts::parse`] over the list `groups`.
    pub(crate) fn parse_in(v: Option<&str>, groups: &[&str]) -> Parts {
        let Some(v) = v.filter(|v| !v.trim().is_empty()) else {
            return Parts(if groups.len() >= 64 { u64::MAX } else { (1 << groups.len()) - 1 });
        };
        let mut bits = 0;
        let mut unknown: Vec<&str> = Vec::new();
        for name in v.split(',').map(|n| n.trim_matches([' ', '\t'])).filter(|n| !n.is_empty()) {
            match groups.iter().position(|g| *g == name) {
                Some(i) => bits |= 1 << i,
                None if !unknown.contains(&name) => {
                    unknown.push(name);
                    host_sys::log::warn(&format!("engine: unknown group {name}"));
                }
                None => {}
            }
        }
        Parts(bits)
    }

    /// Whether the group runs (a name of no group: no).
    #[must_use]
    pub fn on(&self, group: &str) -> bool {
        GROUPS.iter().position(|g| *g == group).is_some_and(|i| self.on_index(i))
    }

    /// Whether the list's `i`th group runs.
    pub(crate) fn on_index(&self, i: usize) -> bool {
        i < 64 && self.0 >> i & 1 != 0
    }
}
