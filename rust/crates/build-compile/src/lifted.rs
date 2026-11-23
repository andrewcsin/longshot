//! What the compile reads in the lift's C (`code_*.c`): where its functions begin, how big the biggest is, what a file
//! costs to compile, and the cut of a chunk into parts (`nx2/lifted_c.py`, `nx2/chunks.py`).
//!
//! Every lifted function's definition is one line at column zero, `void f_<address>(Ctx *__restrict A64_NOESC c) {`, so
//! a scan for that line is all it takes: no C is parsed. The lift writes LF or CRLF line ends.

/// The definition line's text after the name.
const AFTER_NAME: &[u8] = b"(Ctx *__restrict A64_NOESC c) {";

/// A function's definition in a lifted file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Definition {
    /// Where its line starts.
    pub start: usize,
    /// Its name, `f_<address>`: `start..name_end`'s `f_...` part begins at `start + 5`.
    pub name_end: usize,
}

impl Definition {
    /// Its name (`f_<hex>`).
    pub fn name<'t>(&self, text: &'t [u8]) -> &'t [u8] {
        &text[self.start + 5..self.name_end]
    }
}

/// The definition starting at `at`, if one does.
fn definition_at(text: &[u8], at: usize) -> Option<Definition> {
    let rest = text.get(at..)?.strip_prefix(b"void f_")?;
    let hex = rest.iter().take_while(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')).count();
    (hex > 0 && rest[hex..].starts_with(AFTER_NAME)).then_some(Definition { start: at, name_end: at + 7 + hex })
}

/// Every function definition of a lifted file, in order (`lifted_c.definitions`): one at the very start, and one after
/// each line end that a definition follows.
pub fn definitions(text: &[u8]) -> Vec<Definition> {
    let mut out: Vec<Definition> = definition_at(text, 0).into_iter().collect();
    let finder = b"\nvoid f_";
    let mut from = 0;
    while let Some(i) = find(&text[from..], finder) {
        let at = from + i + 1;
        out.extend(definition_at(text, at));
        from = at;
    }
    out
}

/// The first place `needle` is in `hay`.
pub(crate) fn find(hay: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() {
        return Some(0);
    }
    let first = needle[0];
    let mut i = 0;
    while i + needle.len() <= hay.len() {
        {
            let p = hay[i..hay.len() - needle.len() + 1].iter().position(|&b| b == first)?;
            i += p;
            if hay[i..].starts_with(needle) {
                return Some(i);
            }
            i += 1;
        }
    }
    None
}

/// Whether `line` (with its line end) is a lifter's one-line comment: `/* ... */` then LF or CRLF.
fn is_note(line: &[u8]) -> bool {
    let body = line.strip_suffix(b"\n").map(|l| l.strip_suffix(b"\r").unwrap_or(l));
    let Some(body) = body else { return false };
    // (`.` of the Python pattern: anything but a line end, so no LF inside)
    body.len() >= 6 && body.starts_with(b"/* ") && body.ends_with(b" */") && !body.contains(&b'\n')
}

/// Where the functions begin for a cut (`lifted_c.noted_starts`): each definition, from the comment line just before it
/// when the lifter wrote one (the note belongs to its function).
pub fn noted_starts(text: &[u8]) -> Vec<usize> {
    definitions(text)
        .into_iter()
        .map(|d| {
            let start = d.start;
            let head = &text[..start];
            if head.ends_with(b" */\n") || head.ends_with(b" */\r\n") {
                let previous = text[..start - 1].iter().rposition(|&b| b == b'\n').map_or(0, |i| i + 1);
                if is_note(&text[previous..start]) {
                    return previous;
                }
            }
            start
        })
        .collect()
}

/// The head of a piece of a giant function in the compile's copy ([`crate::giants`]):
/// `\nstatic __attribute__((noinline)) [<word> ]uintptr_t s_<hex>_<n>(<no ; or line end>) {`.
fn piece_head_len(text: &[u8], at: usize) -> Option<usize> {
    let lead = b"\nstatic __attribute__((noinline)) ";
    let mut i = at + lead.len();
    if !text.get(at..)?.starts_with(lead) {
        return None;
    }
    let word = |i: usize| text[i..].iter().take_while(|b| b.is_ascii_alphanumeric() || **b == b'_').count();
    // (an optional calling-convention word and a space, then uintptr_t: try with the word first, as the pattern does)
    let w = word(i);
    let after_word = if w > 0 && text.get(i + w) == Some(&b' ') && text[i + w + 1..].starts_with(b"uintptr_t") {
        i + w + 1
    } else {
        i
    };
    i = after_word;
    i += b"uintptr_t s_".len();
    if !text[after_word..].starts_with(b"uintptr_t s_") {
        return None;
    }
    let hex = text[i..].iter().take_while(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')).count();
    if hex == 0 {
        return None;
    }
    // ([0-9a-f]+ then _ then digits: a hex run that swallowed digits after an underscore cannot, `_` is not hex)
    i += hex;
    if text.get(i) != Some(&b'_') {
        return None;
    }
    i += 1;
    let digits = text[i..].iter().take_while(|b| b.is_ascii_digit()).count();
    if digits == 0 || text.get(i + digits) != Some(&b'(') {
        return None;
    }
    i += digits + 1;
    // ([^;\n]*\) \{: the last ") {" before a ; or a line end)
    let stop = text[i..].iter().position(|&b| b == b';' || b == b'\n').map_or(text.len(), |p| i + p);
    let tail = &text[i..stop];
    let close = tail.windows(3).rposition(|w| w == b") {")?;
    Some(i + close + 3 - at)
}

/// The largest function of a lifted file's text, in bytes (`build.py`'s `largest_function`): each function from the
/// line end before its definition, as the memory need was first measured; a giant's pieces are functions of their own.
pub fn largest_function(text: &[u8]) -> usize {
    let mut starts: Vec<i64> = definitions(text).iter().map(|d| d.start as i64 - 1).collect();
    let mut at = 0;
    while let Some(i) = find(&text[at..], b"\nstatic __attribute__((noinline)) ") {
        let p = at + i;
        match piece_head_len(text, p) {
            Some(len) => {
                starts.push(p as i64);
                at = p + len;
            }
            None => at = p + 1,
        }
    }
    starts.sort_unstable();
    starts.push(text.len() as i64);
    starts.windows(2).map(|w| (w[1] - w[0]) as usize).max().unwrap_or(0)
}

/// A function's compile time grows with the square of its size (LLVM's passes over one flow graph of tens of thousands
/// of blocks). Fitted to a cold build of the 48 chunks at -O1 on a 24-thread desktop: seconds ~ 1.5 x MB + 4.4 x MB^2
/// per function, so a function of this many bytes costs twice its size.
const QUAD: u64 = 350_000;

/// A function's estimated compile cost, in bytes of plain code (`chunks.fn_cost`).
pub fn fn_cost(size: u64) -> u64 {
    size + size * size / QUAD
}

/// The estimated compile cost of a file of lifted functions (`chunks.text_cost`).
pub fn text_cost(text: &[u8]) -> u64 {
    let mut marks = noted_starts(text);
    marks.push(text.len());
    marks[0] as u64 + marks.windows(2).map(|w| fn_cost((w[1] - w[0]) as u64)).sum::<u64>()
}

/// A chunk's text cut at function starts into parts of about equal cost when its cost is past `budget` by half
/// (`chunks._cut`): the parts' texts (each with the chunk's declarations before its first function) and costs, the
/// chunk's own first part first; `None` when it stays whole.
pub fn cut(text: &[u8], budget: u64) -> Option<Vec<(Vec<u8>, u64)>> {
    let marks = noted_starts(text);
    if marks.len() < 2 {
        return None;
    }
    let ends: Vec<usize> = marks[1..].iter().copied().chain([text.len()]).collect();
    let cost: Vec<u64> = marks.iter().zip(&ends).map(|(a, b)| fn_cost((b - a) as u64)).collect();
    let total: u64 = cost.iter().sum();
    if total <= budget * 3 / 2 {
        return None;
    }
    let parts = total.div_ceil(budget.max(1));
    let (mut cuts, mut run, mut k) = (vec![0usize], 0u64, 1u64);
    for (i, &c) in cost.iter().enumerate() {
        if i > 0 && run >= total * k / parts {
            cuts.push(i);
            k = run * parts / total + 1; // (past a giant function: the next share, not a sliver after it)
        }
        run += c;
    }
    if cuts.len() < 2 {
        return None; // (no cut: a giant function last, past every share)
    }
    let bounds: Vec<usize> = cuts.iter().map(|&i| marks[i]).chain([text.len()]).collect();
    let preamble = &text[..marks[0]];
    let pieces = (0..cuts.len())
        .map(|j| {
            let body =
                if j == 0 { text[..bounds[1]].to_vec() } else { [preamble, &text[bounds[j]..bounds[j + 1]]].concat() };
            let end = if j + 1 < cuts.len() { cuts[j + 1] } else { cost.len() };
            (body, preamble.len() as u64 + cost[cuts[j]..end].iter().sum::<u64>())
        })
        .collect();
    Some(pieces)
}

/// The lift's estimate of each file's compile cost (`gen/chunk_costs.txt`, a `<file> <cost>` a line).
pub fn chunk_costs(text: &str) -> std::collections::HashMap<String, u64> {
    text.lines()
        .filter_map(|line| {
            let (name, n) = line.split_once(' ')?;
            Some((name.to_string(), n.trim().parse().ok()?))
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const A: &str = "void f_10(Ctx *__restrict A64_NOESC c) {\n  x;\n}\n";
    const B: &str = "/* note */\nvoid f_2a(Ctx *__restrict A64_NOESC c) {\n  yyyyyy;\n}\n";

    #[test]
    fn definitions_are_found_at_the_start_and_after_line_ends() {
        let text = format!("{A}int other;\n{B}void f_zz(Ctx *__restrict A64_NOESC c) {{\n");
        let defs = definitions(text.as_bytes());
        let names: Vec<&[u8]> = defs.iter().map(|d| d.name(text.as_bytes())).collect();
        assert_eq!(names, [b"f_10".as_slice(), b"f_2a"]);
        assert_eq!(defs[0].start, 0);
        // (the note before f_2a is its function's)
        assert_eq!(noted_starts(text.as_bytes())[1], A.len() + "int other;\n".len());
    }

    #[test]
    fn the_largest_function_counts_from_the_line_end_before_it() {
        let text = format!("{A}{B}");
        // (values from build.py's largest_function: f_2a from the line end before its line to the end, 59 bytes)
        assert_eq!(largest_function(text.as_bytes()), 59);
        let piece = "\nstatic __attribute__((noinline)) s_1_CC uintptr_t s_1_0(s_1_ARGS) {\n}\n";
        assert_eq!(piece_head_len(piece.as_bytes(), 0), Some(piece.len() - 3));
        let decl = "\nstatic __attribute__((noinline)) s_1_CC uintptr_t s_1_0(s_1_ARGS);\n";
        assert_eq!(piece_head_len(decl.as_bytes(), 0), None);
        assert_eq!(largest_function(format!("{A}{piece}{B}").as_bytes()), 81);
    }

    #[test]
    fn costs_grow_with_the_square() {
        assert_eq!(fn_cost(350_000), 700_000);
        assert_eq!(text_cost(b"no functions"), 12);
        let c = chunk_costs("code_001.c 120\nbad\ncode_hot.c x\n");
        assert_eq!(c.len(), 1);
        assert_eq!(c["code_001.c"], 120);
    }
}
