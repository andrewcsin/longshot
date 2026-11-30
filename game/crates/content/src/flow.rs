//! A new event flow's file (BFEVFL, version 0.4.0.0, as the game's are: one flowchart), written whole. [`crate::evfl`]
//! changes the game's own; this makes one of the mod's, for `content.talk` ([`crate::plan`]).
//!
//! The layout is the one the Clawshot contributors found in this game's files (github.com/hiKareeem/Clawshot, MIT), over
//! the public description on the ZeldaMods wiki: header; the flowchart pointer and its dictionary; an empty timeline
//! dictionary; the flowchart (header, actors, events, the entry points' dictionary, entry points, then each event's cases
//! and params, each actor's params and names, each entry point's sub-flow events); the string pool, every name once; the
//! relocation table. Written from those facts; no code of theirs is here.
//!
//! Only what a conversation needs is written: actions, switches and sub-flows.

/// An index that names no event, actor or entry point.
pub const NONE: u16 = 0xffff;

/// A parameter's value.
#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    /// A 32-bit integer.
    Int(i32),
    /// A bool.
    Bool(bool),
    /// A float.
    Float(f32),
    /// A text.
    Text(String),
}

/// Parameters, in their order.
pub type Params = Vec<(String, Value)>;

/// One of the flow's actors.
#[derive(Debug, Clone, PartialEq)]
pub struct Actor {
    /// Its name (`Npc_EventStarter`).
    pub name: String,
    /// The actions its events run.
    pub actions: Vec<String>,
    /// The queries its switches ask.
    pub queries: Vec<String>,
    /// Its params.
    pub params: Params,
}

/// What an event does.
#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    /// An action of an actor's.
    Action {
        /// The actor's index.
        actor: u16,
        /// The action's, in the actor's list.
        action: u16,
        /// Its params (none: none).
        params: Option<Params>,
        /// The next event.
        next: u16,
    },
    /// A query of an actor's, and where each answer leads.
    Switch {
        /// The actor's index.
        actor: u16,
        /// The query's, in the actor's list.
        query: u16,
        /// Its params (none: none).
        params: Option<Params>,
        /// Each answer and its event.
        cases: Vec<(u32, u16)>,
    },
    /// Another flow's entry point, run and returned from.
    SubFlow {
        /// The flow.
        flow: String,
        /// Its entry point.
        entry: String,
        /// Its params (none: none).
        params: Option<Params>,
        /// The next event.
        next: u16,
    },
}

/// A flow: one flowchart.
#[derive(Debug, Clone, PartialEq)]
pub struct Flow {
    /// Its name, its file's.
    pub name: String,
    /// Its actors.
    pub actors: Vec<Actor>,
    /// Its events; each is named `Event<n>`.
    pub events: Vec<Event>,
    /// Its entry points: a name, and the event it starts at.
    pub entries: Vec<(String, u16)>,
}

impl Flow {
    /// The sub-flow events an entry point reaches, by index.
    fn sub_flows(&self, main: u16) -> Vec<u16> {
        let mut seen = vec![false; self.events.len()];
        let mut open = vec![main];
        while let Some(i) = open.pop() {
            let Some(e) = self.events.get(usize::from(i)) else { continue };
            if std::mem::replace(&mut seen[usize::from(i)], true) {
                continue;
            }
            match e {
                Event::Action { next, .. } | Event::SubFlow { next, .. } => open.push(*next),
                Event::Switch { cases, .. } => open.extend(cases.iter().map(|c| c.1)),
            }
        }
        let is = |i: &usize| seen[*i] && matches!(self.events[*i], Event::SubFlow { .. });
        (0..self.events.len()).filter(is).map(u16_of).collect()
    }
}

fn u16_of(n: usize) -> u16 {
    u16::try_from(n).unwrap_or(NONE)
}
fn u32_of(n: usize) -> u32 {
    u32::try_from(n).unwrap_or(u32::MAX)
}

/// Bit `i` of a name as the dictionaries count them: from the lowest bit of its last byte.
fn bit(key: &[u8], i: i32) -> usize {
    let Ok(i) = usize::try_from(i) else { return 0 };
    match key.len().checked_sub(1 + i / 8) {
        Some(at) => usize::from(key[at] >> (i % 8) & 1),
        None => 0,
    }
}

/// The radix tree of a dictionary of `names`: each entry's bit and its two children, the root (bit -1) first.
fn tree(names: &[&str]) -> Vec<(i32, [usize; 2])> {
    let mut keys: Vec<&[u8]> = vec![b""];
    let mut nodes: Vec<(i32, [usize; 2])> = vec![(-1, [0, 0])];
    for (k, name) in names.iter().enumerate() {
        let (me, key) = (k + 1, name.as_bytes());
        let (mut prev, mut cur) = (0, nodes[0].1[0]);
        while nodes[prev].0 < nodes[cur].0 {
            (prev, cur) = (cur, nodes[cur].1[bit(key, nodes[cur].0)]);
        }
        let other = keys[cur];
        let bits = i32::try_from(8 * key.len().max(other.len())).unwrap_or(i32::MAX);
        // (a name twice differs nowhere: it keeps the entry of the first)
        let differ = (0..bits).find(|&i| bit(key, i) != bit(other, i)).unwrap_or(bits);
        let (mut prev, mut cur) = (0, nodes[0].1[0]);
        while nodes[prev].0 < nodes[cur].0 && nodes[cur].0 < differ {
            (prev, cur) = (cur, nodes[cur].1[bit(key, nodes[cur].0)]);
        }
        keys.push(key);
        nodes.push((differ, if bit(key, differ) == 1 { [cur, me] } else { [me, cur] }));
        let side = if prev == 0 { 0 } else { bit(key, nodes[prev].0) };
        nodes[prev].1[side] = me;
    }
    nodes
}

#[derive(Default)]
struct Out {
    b: Vec<u8>,
    /// The pointer fields the relocation table names.
    pointers: Vec<usize>,
    /// The fields that point to a name in the pool.
    names: Vec<(usize, String)>,
}

impl Out {
    fn align(&mut self, n: usize) {
        while !self.b.len().is_multiple_of(n) {
            self.b.push(0);
        }
    }
    fn room(&mut self, n: usize) -> usize {
        let at = self.b.len();
        self.b.resize(at + n, 0);
        at
    }
    fn u8(&mut self, at: usize, v: u8) {
        self.b[at] = v;
    }
    fn u16(&mut self, at: usize, v: u16) {
        self.b[at..at + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn u32(&mut self, at: usize, v: u32) {
        self.b[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn u64(&mut self, at: usize, v: usize) {
        self.b[at..at + 8].copy_from_slice(&(v as u64).to_le_bytes());
    }
    /// A pointer field, relocated (a null one too, as the game's array fields are).
    fn pointer(&mut self, at: usize, to: usize) {
        self.u64(at, to);
        self.pointers.push(at);
    }
    fn name(&mut self, at: usize, s: &str) {
        self.names.push((at, s.to_owned()));
        self.pointers.push(at);
    }
    /// A length and a text, where it stands.
    fn text(&mut self, s: &str) -> usize {
        let at = self.b.len();
        let s = &s.as_bytes()[..s.len().min(0xffff)];
        self.b.extend_from_slice(&u16_of(s.len()).to_le_bytes());
        self.b.extend_from_slice(s);
        self.b.push(0);
        at
    }
    fn dictionary(&mut self, names: &[&str]) -> usize {
        self.align(8);
        let at = self.room(0x18 + 0x10 * names.len());
        self.b[at..at + 4].copy_from_slice(b"DIC ");
        self.u32(at + 4, u32_of(names.len()));
        for (i, (bit, child)) in tree(names).into_iter().enumerate() {
            let e = at + 8 + 0x10 * i;
            self.u32(e, bit.cast_unsigned());
            self.u16(e + 4, u16_of(child[0]));
            self.u16(e + 6, u16_of(child[1]));
            self.name(e + 8, if i > 0 { names[i - 1] } else { "" });
        }
        at
    }
    /// A container of params.
    fn params(&mut self, params: &Params) -> usize {
        self.align(8);
        let at = self.room(0x10 + 8 * params.len());
        self.u8(at, 1);
        self.u16(at + 2, u16_of(params.len()));
        let names: Vec<&str> = params.iter().map(|(k, _)| k.as_str()).collect();
        let dic = self.dictionary(&names);
        self.pointer(at + 8, dic);
        for (i, (_, v)) in params.iter().enumerate() {
            self.align(8);
            let item = self.room(0x18);
            self.u16(item + 2, 1);
            let kind = match v {
                Value::Int(n) => {
                    self.u32(item + 0x10, n.cast_unsigned());
                    2
                }
                Value::Bool(b) => {
                    self.u32(item + 0x10, if *b { 0x8000_0001 } else { 0 });
                    3
                }
                Value::Float(f) => {
                    self.u32(item + 0x10, f.to_bits());
                    4
                }
                Value::Text(s) => {
                    let text = self.text(s);
                    self.pointer(item + 0x10, text);
                    5
                }
            };
            self.u8(item, kind);
            self.align(8);
            self.pointer(at + 0x10 + 8 * i, item);
        }
        at
    }
    fn optional_params(&mut self, field: usize, params: Option<&Params>) {
        if let Some(p) = params {
            let at = self.params(p);
            self.pointer(field, at);
        }
    }
    fn name_list(&mut self, field: usize, names: &[String]) {
        self.align(8);
        let at = if names.is_empty() { 0 } else { self.room(8 * names.len()) };
        for (i, n) in names.iter().enumerate() {
            self.name(at + 8 * i, n);
        }
        self.pointer(field, at);
    }
    fn event(&mut self, at: usize, n: usize, e: &Event) {
        self.name(at, &format!("Event{n}"));
        match e {
            Event::Action { actor, action, params, next } => {
                for (k, v) in [*next, *actor, *action].into_iter().enumerate() {
                    self.u16(at + 0xa + 2 * k, v);
                }
                self.optional_params(at + 0x10, params.as_ref());
            }
            Event::Switch { actor, query, params, cases } => {
                self.u8(at + 8, 1);
                for (k, v) in [u16_of(cases.len()), *actor, *query].into_iter().enumerate() {
                    self.u16(at + 0xa + 2 * k, v);
                }
                self.align(8);
                let list = if cases.is_empty() { 0 } else { self.room(8 * cases.len()) };
                for (k, (answer, event)) in cases.iter().enumerate() {
                    self.u32(list + 8 * k, *answer);
                    self.u16(list + 8 * k + 4, *event);
                }
                self.pointer(at + 0x18, list);
                self.optional_params(at + 0x10, params.as_ref());
            }
            Event::SubFlow { flow, entry, params, next } => {
                self.u8(at + 8, 4);
                self.u16(at + 0xa, *next);
                self.optional_params(at + 0x10, params.as_ref());
                self.name(at + 0x18, flow);
                self.name(at + 0x20, entry);
            }
        }
    }
    fn flowchart(&mut self, f: &Flow) -> usize {
        let at = self.room(0x48);
        self.b[at..at + 4].copy_from_slice(b"EVFL");
        let (actions, queries) = f.actors.iter().fold((0, 0), |(a, q), x| (a + x.actions.len(), q + x.queries.len()));
        let counts = [f.actors.len(), actions, queries, f.events.len(), f.entries.len()];
        for (k, n) in counts.into_iter().enumerate() {
            self.u16(at + 0x10 + 2 * k, u16_of(n));
        }
        self.name(at + 0x20, &f.name);
        let actors = if f.actors.is_empty() { 0 } else { self.room(0x38 * f.actors.len()) };
        self.pointer(at + 0x28, actors);
        let events = if f.events.is_empty() { 0 } else { self.room(0x30 * f.events.len()) };
        self.pointer(at + 0x30, events);
        let names: Vec<&str> = f.entries.iter().map(|e| e.0.as_str()).collect();
        let dic = self.dictionary(&names);
        self.pointer(at + 0x38, dic);
        let entries = if f.entries.is_empty() { 0 } else { self.room(0x20 * f.entries.len()) };
        self.pointer(at + 0x40, entries);
        let subs: Vec<Vec<u16>> = f.entries.iter().map(|e| f.sub_flows(e.1)).collect();
        for (i, (_, main)) in f.entries.iter().enumerate() {
            self.u16(entries + 0x20 * i + 0x18, u16_of(subs[i].len()));
            self.u16(entries + 0x20 * i + 0x1c, *main);
        }
        for (i, e) in f.events.iter().enumerate() {
            self.event(events + 0x30 * i, i, e);
        }
        for (i, a) in f.actors.iter().enumerate() {
            let h = actors + 0x38 * i;
            self.u16(h + 0x30, u16_of(a.actions.len()));
            self.u16(h + 0x32, u16_of(a.queries.len()));
            self.u16(h + 0x34, NONE);
            self.u8(h + 0x36, 1);
            self.name(h, &a.name);
            self.name(h + 8, "");
            self.name(h + 0x10, "");
            self.optional_params(h + 0x28, Some(&a.params));
            self.name_list(h + 0x18, &a.actions);
            self.name_list(h + 0x20, &a.queries);
        }
        for (i, list) in subs.iter().enumerate() {
            let e = entries + 0x20 * i;
            self.align(8);
            let to = if list.is_empty() { 0 } else { self.room(2 * list.len()) };
            for (k, n) in list.iter().enumerate() {
                self.u16(to + 2 * k, *n);
            }
            self.pointer(e, to);
            self.align(8);
            // (no variables: an empty dictionary's room all the same)
            self.room(0x18);
            self.pointer(e + 0x10, 0);
        }
        at
    }
    /// The names, each once, in the order of their bits read from the last byte's lowest: where the pool starts, and
    /// where the file's name stands.
    fn pool(&mut self, name: &str) -> (usize, usize) {
        self.align(8);
        let at = self.room(0x14);
        let fields = std::mem::take(&mut self.names);
        let mut all: Vec<&str> =
            fields.iter().map(|(_, s)| s.as_str()).chain([name]).filter(|s| !s.is_empty()).collect();
        let key = |s: &str| s.bytes().rev().map(u8::reverse_bits).collect::<Vec<u8>>();
        all.sort_by_cached_key(|s| key(s));
        all.dedup();
        self.b[at..at + 4].copy_from_slice(b"STR ");
        self.u32(at + 0x10, u32_of(all.len()));
        let mut place = std::collections::HashMap::new();
        for s in std::iter::once("").chain(all) {
            place.insert(s, self.text(s));
            self.align(2);
        }
        for (field, s) in &fields {
            self.u64(*field, place.get(s.as_str()).copied().unwrap_or(0));
        }
        (at, place.get(name).copied().unwrap_or(0))
    }
    fn relocations(&mut self, end: usize) -> usize {
        self.align(8);
        let at = self.b.len();
        let mut fields = std::mem::take(&mut self.pointers);
        fields.sort_unstable();
        fields.dedup();
        let mut groups: Vec<(u32, u32)> = Vec::new();
        for f in fields {
            match groups.last_mut() {
                Some((base, mask)) if f < *base as usize + 8 * 32 => *mask |= 1 << ((f - *base as usize) / 8),
                _ => groups.push((u32_of(f), 1)),
            }
        }
        let head = self.room(0x10 + 0x18 + 8 * groups.len());
        self.b[head..head + 4].copy_from_slice(b"RELT");
        self.u32(head + 4, u32_of(at));
        self.u32(head + 8, 1);
        self.u32(head + 0x18, 0);
        self.u32(head + 0x1c, u32_of(end));
        self.u32(head + 0x24, u32_of(groups.len()));
        for (k, (base, mask)) in groups.into_iter().enumerate() {
            self.u32(head + 0x28 + 8 * k, base);
            self.u32(head + 0x2c + 8 * k, mask);
        }
        at
    }
}

/// The flow's file, decompressed.
#[must_use]
pub fn write(f: &Flow) -> Vec<u8> {
    let mut o = Out::default();
    o.room(0x48);
    o.b[..8].copy_from_slice(b"BFEVFL\0\0");
    o.b[8..0x10].copy_from_slice(&[0, 4, 0, 0, 0xff, 0xfe, 3, 0]);
    o.u16(0x20, 1);
    let chart = o.room(8);
    o.pointer(0x28, chart);
    let dic = o.dictionary(&[&f.name]);
    o.pointer(0x30, dic);
    o.pointer(0x38, 0);
    let empty = o.dictionary(&[]);
    o.pointer(0x40, empty);
    let block = o.flowchart(f);
    o.pointer(chart, block);
    let (pool, name) = o.pool(&f.name);
    let end = o.b.len();
    o.u32(block + 4, u32_of(pool - block));
    let relocations = o.relocations(end);
    let size = o.b.len();
    o.u32(0x10, u32_of(name + 2));
    o.u16(0x16, u16_of(block));
    o.u32(0x18, u32_of(relocations));
    o.u32(0x1c, u32_of(size));
    o.b
}

#[cfg(test)]
mod tests {
    use super::*;

    fn made() -> Flow {
        let text = |k: &str, v: &str| (k.to_owned(), Value::Text(v.to_owned()));
        Flow {
            name: "M00000000_Talk".to_owned(),
            actors: vec![
                Actor {
                    name: "Npc_EventStarter".to_owned(),
                    actions: vec!["EventTalk".to_owned()],
                    queries: Vec::new(),
                    params: vec![("ExceptionalBindType".to_owned(), Value::Int(1))],
                },
                Actor {
                    name: "GameDataActor".to_owned(),
                    actions: vec!["EventTriggerSetGameDataBool".to_owned()],
                    queries: vec!["EventQueryIsGameDataBool".to_owned()],
                    params: vec![text("UseEventAS", "none")],
                },
            ],
            events: vec![
                Event::SubFlow { flow: "InitTalk".to_owned(), entry: "InitTalk".to_owned(), params: None, next: 1 },
                Event::Switch {
                    actor: 1,
                    query: 0,
                    params: Some(vec![("Index".to_owned(), Value::Int(-1)), text("GameDataName", "Flag")]),
                    cases: vec![(0, 2)],
                },
                Event::Action {
                    actor: 0,
                    action: 0,
                    params: Some(vec![
                        text("MessageId", "EventFlowMsg/A:B"),
                        ("IsWaitEnd".to_owned(), Value::Bool(true)),
                        ("Rate".to_owned(), Value::Float(0.5)),
                    ]),
                    next: NONE,
                },
                Event::Action { actor: 1, action: 0, params: None, next: NONE },
            ],
            entries: vec![("Talk".to_owned(), 0), ("Near".to_owned(), 3)],
        }
    }

    #[test]
    fn a_flow_reads_back_by_the_patches_reader() {
        let b = write(&made());
        assert!(crate::evfl::is_flow(&b));
        assert_eq!(b.len(), u32::from_le_bytes(b[0x1c..0x20].try_into().unwrap()) as usize);
        assert_eq!(
            crate::evfl::sub_flows(&b, "Talk").unwrap(),
            [("InitTalk".to_owned(), "InitTalk".to_owned())],
            "the entry point's own sub-flows"
        );
        assert!(crate::evfl::sub_flows(&b, "Near").unwrap().is_empty());
        assert_eq!(crate::evfl::sub_flows(&b, "Nothing"), None);
    }

    #[test]
    fn every_pointer_is_in_the_relocation_table_and_inside_the_file() {
        let b = write(&made());
        let u32_at = |at: usize| u32::from_le_bytes(b[at..at + 4].try_into().unwrap()) as usize;
        let relt = u32_at(0x18);
        assert_eq!(&b[relt..relt + 4], b"RELT");
        let end = u32_at(relt + 0x1c);
        for k in 0..u32_at(relt + 0x24) {
            let (base, mask) = (u32_at(relt + 0x28 + 8 * k), u32_at(relt + 0x2c + 8 * k));
            for bit in (0..32).filter(|bit| mask >> bit & 1 == 1) {
                let to = u64::from_le_bytes(b[base + 8 * bit..base + 8 * bit + 8].try_into().unwrap());
                assert!(to < end as u64, "a pointer at {:#x} past the data", base + 8 * bit);
            }
        }
    }

    #[test]
    fn a_dictionary_finds_each_name() {
        let names = ["IsWaitEnd", "IsCloseDialog", "A", "AB", "ChoiceLabel1", "ChoiceLabel2", "ASName"];
        let nodes = tree(&names);
        for (k, name) in names.iter().enumerate() {
            let (mut prev, mut cur) = (0, nodes[0].1[0]);
            while nodes[prev].0 < nodes[cur].0 {
                (prev, cur) = (cur, nodes[cur].1[bit(name.as_bytes(), nodes[cur].0)]);
            }
            assert_eq!(cur, k + 1, "{name}");
        }
    }
}
