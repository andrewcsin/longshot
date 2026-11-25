//! The place a map of the game is, in English (host/oot_area_names.c): what the area names' banner shows (it was
//! `oot::sysmods::area_names`; the Discord status names the place as the player's game does, through the API). No
//! game state: a map's name in, a place out.
//!
//! The game names its maps in its data (`Banc/GameBancParam/<map>.game__banc__GameBancParam.bgyml`: 80 of them on the
//! supported build), with the age, a changed state or Master Quest as a suffix: `_Child`, `_Adult`, `_Alternative`
//! (Kakariko after the fire, Zora's Domain frozen), `_MQ`. The suffixes are taken off and the rest looked up; a few
//! places are named by the age (the market's ruins). The rooms of the bosses and of the fights inside a dungeon are
//! maps of their own (`GohmaStage`): they get the fight's name. The names are the places' usual English ones; the
//! game's own, translated, are in its message files and not read here.

/// Each map's place: exact names first (a place named by the age or state), then the places, the dungeons, the
/// bosses' rooms, the fights inside a dungeon and the rest.
pub const NAMES: &[(&str, &str)] = &[
    ("Market_Adult", "Market Ruins"),
    ("KakarikoVillage_Adult_Alternative", "Kakariko Village"),
    ("ZoraDomain_Adult_Alternative", "Zora's Domain (frozen)"),
    // places
    ("KokiriForest", "Kokiri Forest"),
    ("LostWood", "Lost Woods"),
    ("SacredForestMeadow", "Sacred Forest Meadow"),
    ("HyruleField", "Hyrule Field"),
    ("Market", "Hyrule Market"),
    ("HyruleCastle", "Hyrule Castle"),
    ("GanonCastle", "Ganon's Castle"),
    ("KakarikoVillage", "Kakariko Village"),
    ("Graveyard", "Kakariko Graveyard"),
    ("DeathMountainTrail", "Death Mountain Trail"),
    ("DeathMountainCrater", "Death Mountain Crater"),
    ("GoronCity", "Goron City"),
    ("ZoraRiver", "Zora's River"),
    ("ZoraDomain", "Zora's Domain"),
    ("ZoraFountain", "Zora's Fountain"),
    ("GerudoValley", "Gerudo Valley"),
    ("GerudoFortress", "Gerudo's Fortress"),
    ("HountedWasteland", "Haunted Wasteland"), // (the game's spelling)
    ("DesertColossus", "Desert Colossus"),
    ("SageRoom", "Chamber of Sages"),
    // dungeons
    ("InsideTheDekuTree", "Inside the Deku Tree"),
    ("DodongoCavern", "Dodongo's Cavern"),
    ("InsideJabuJabuBelly", "Inside Jabu-Jabu's Belly"),
    ("ForestTemple", "Forest Temple"),
    ("FireTemple", "Fire Temple"),
    ("WaterTemple", "Water Temple"),
    ("ShadowTemple", "Shadow Temple"),
    ("SpiritTemple", "Spirit Temple"),
    ("BottomOfTheWell", "Bottom of the Well"),
    ("IceCavern", "Ice Cavern"),
    ("GerudoTrainingGround", "Gerudo Training Ground"),
    ("InsideGanonCastle", "Inside Ganon's Castle"),
    ("CrumblingGanonCastle", "Escaping Ganon's Castle"),
    // the bosses' rooms
    ("GohmaStage", "Fighting Queen Gohma"),
    ("DodongoStage", "Fighting King Dodongo"),
    ("BarinadeStage", "Fighting Barinade"),
    ("PhantomGanonStage", "Fighting Phantom Ganon"),
    ("VolvagiaStage", "Fighting Volvagia"),
    ("MorphaStage", "Fighting Morpha"),
    ("BongoBongoStage", "Fighting Bongo Bongo"),
    ("TwinrovaStage", "Fighting Twinrova"),
    ("GanondorfStage", "Fighting Ganondorf"),
    ("GanonStage", "Fighting Ganon"),
    ("FinalBattleField", "The Final Battle"),
    // the fights inside a dungeon
    ("BigOctoStage", "Fighting Big Octo"),
    ("DarkLinkStage", "Fighting Dark Link"),
    ("DeadHandStage", "Fighting Dead Hand"),
    ("DinolfosStage", "Fighting Dinolfos"),
    ("FlareDancerStage", "Fighting Flare Dancer"),
    ("GerudoThiefStage", "Fighting the Gerudo"),
    ("IronKnuckleBlackStage", "Fighting an Iron Knuckle"),
    ("IronKnuckleWhiteStage", "Fighting an Iron Knuckle"),
    ("LizalfosStage", "Fighting Lizalfos"),
    ("MegStage", "Fighting Meg"),
    ("NaboruStage", "Fighting Nabooru"),
    ("StalfosStage", "Fighting Stalfos"),
    ("StalfosWeakStage", "Fighting Stalfos"),
    ("WolfosStage", "Fighting Wolfos"),
    ("WolfosWhiteStage", "Fighting White Wolfos"),
    // the rest
    ("BossRushIntervalRoom", "Boss Rush"),
    ("EnemyMuseum", "Enemy Museum"),
    ("Demo_ShootingLocation_Tapestry_ED", "The Ending"),
];

/// The most bytes of a map's name looked at (the C's 96-byte key, its NUL included).
const KEY_MAX: usize = 95;

/// `s` without `suffix`, when it ends with it and is longer.
fn strip<'a>(s: &'a str, suffix: &str) -> Option<&'a str> {
    (s.len() > suffix.len()).then(|| s.strip_suffix(suffix)).flatten()
}

fn lookup(key: &str) -> Option<&'static str> {
    NAMES.iter().find(|(map, _)| *map == key).map(|&(_, name)| name)
}

/// The place `map` (the game's own map name, `Sequence_CurrentBanc`: `"KakarikoVillage_Adult"`) is, in English
/// (`"Kakariko Village"`; `hos_oot_area_name`). A map the table does not know is spelt out from its name
/// (`"SomeNewPlace_Child"`: `"Some New Place"`). `None` for an empty map.
#[must_use]
pub fn area_name(map: &str) -> Option<String> {
    if map.is_empty() {
        return None;
    }
    // (the C's key holds 95 bytes: cut there, on a letter's edge)
    let mut end = map.len().min(KEY_MAX);
    while !map.is_char_boundary(end) {
        end -= 1;
    }
    let mut key = &map[..end];
    let mq = match strip(key, "_MQ") {
        // (Master Quest's: the same place)
        Some(k) => {
            key = k;
            true
        }
        None => false,
    };
    let mut name = lookup(key);
    if name.is_none() {
        key = strip(key, "_Alternative").unwrap_or(key);
        name = lookup(key);
        if name.is_none()
            && let Some(k) = strip(key, "_Child").or_else(|| strip(key, "_Adult"))
        {
            key = k;
            name = lookup(key);
        }
    }
    if let Some(name) = name {
        return Some(if mq { format!("{name} (Master Quest)") } else { name.to_owned() });
    }
    Some(spelt_out(key))
}

/// A name not in the table spelt out: a space before each capital that follows a small letter, `_` as a space, runs
/// of spaces as one, none at the end.
fn spelt_out(key: &str) -> String {
    let mut out = String::with_capacity(key.len() + 8);
    let mut prev: Option<char> = None;
    for ch in key.chars() {
        let c = if ch == '_' { ' ' } else { ch };
        if prev.is_some_and(|p| p.is_ascii_lowercase()) && c.is_ascii_uppercase() {
            out.push(' ');
        }
        if !(c == ' ' && out.ends_with(' ')) {
            out.push(c);
        }
        prev = Some(ch);
    }
    out.truncate(out.trim_end_matches(' ').len());
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_suffixes_come_off() {
        assert_eq!(area_name("KakarikoVillage_Adult").as_deref(), Some("Kakariko Village"));
        assert_eq!(area_name("Market_Adult").as_deref(), Some("Market Ruins"), "named by the age");
        assert_eq!(area_name("ZoraDomain_Adult_Alternative").as_deref(), Some("Zora's Domain (frozen)"));
        assert_eq!(area_name("ForestTemple_MQ").as_deref(), Some("Forest Temple (Master Quest)"));
        assert_eq!(area_name("GohmaStage").as_deref(), Some("Fighting Queen Gohma"));
        assert_eq!(area_name(""), None);
    }

    #[test]
    fn a_map_not_known_is_spelt_out() {
        assert_eq!(area_name("SomeNewPlace_Child").as_deref(), Some("Some New Place"));
        assert_eq!(area_name("Odd__Name_").as_deref(), Some("Odd Name"));
        assert_eq!(area_name("_MQ").as_deref(), Some(" MQ"), "a suffix alone is no suffix (its space kept, as the C)");
    }
}
