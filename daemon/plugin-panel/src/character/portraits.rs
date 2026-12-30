//! Original 16 × 16 portraits. Only these local constant tiles ever become
//! markup. A custom icon remains the text node supplied by its author.
use std::fmt::Write;

struct Tile {
    colors: [&'static str; 6],
    rows: [&'static str; 16],
}

// Ink, base, highlight, face, accent, light. The silhouettes remain distinct
// without colour, including the visor, headphones and asymmetric fringe.
const ALICE: Tile = Tile {
    colors: ["141934", "314582", "6B88DE", "FFE0D4", "FF737C", "FFF8C6"],
    rows: [
        "......11........",
        "....1122111.....",
        "...1222111211...",
        "..122111111121..",
        "..121111111151..",
        ".01111011115551.",
        ".01110310111511.",
        "1011033330011101",
        "1010300333003101",
        "0010315333153100",
        "0100331333130010",
        "0100343333430010",
        "010..0333330.010",
        "000...10001..000",
        ".0...4455544..0.",
        "....440252044...",
    ],
};
const CONCIERGE: Tile = Tile {
    colors: ["09182F", "295674", "5C99AE", "9ADCE9", "57E3E1", "EFFAFF"],
    rows: [
        ".......44.......",
        ".......11.......",
        "....22233222....",
        "...2333333332...",
        "..231111111132..",
        "..210000000012..",
        ".42100000000124.",
        ".42105400450124.",
        ".42104400440124.",
        ".42100000000124.",
        "..210000000012..",
        "...1112222111...",
        ".....322223.....",
        "......1001......",
        "....22155122....",
        "...3314444133...",
    ],
};
const FIREFLY: Tile = Tile {
    colors: ["2A1034", "652868", "B7569E", "F39BA7", "FF5A48", "FFE895"],
    rows: [
        "..4..........4..",
        ".44....22....44.",
        ".45..221122..54.",
        ".44421111112444.",
        "..411111111114..",
        "..121001100121..",
        ".12100000000121.",
        ".11045000054011.",
        ".11045500554011.",
        ".11004400440011.",
        ".01100000000110.",
        "..010053350010..",
        "...1000330001...",
        "....11000011....",
        ".....104401.....",
        "...2211551122...",
    ],
};
const MAX: Tile = Tile {
    colors: ["281D26", "714634", "C58751", "FAD1A5", "F59736", "FFF0CE"],
    rows: [
        "................",
        "......44444.....",
        "....44554554....",
        "...4444454444...",
        "..14444444444...",
        "..1444444444444.",
        "..11022111101...",
        ".2100333333002..",
        ".2100003300002..",
        ".2100550055002..",
        ".2110003300012..",
        "..11333333311...",
        "...110555501....",
        "....1112211.....",
        "...2210000122...",
        "..444155551444..",
    ],
};
const LISA: Tile = Tile {
    colors: ["3B202F", "974867", "E17890", "FFE3D7", "8EE6C4", "FFEDD1"],
    rows: [
        "...11...........",
        "..122111111.....",
        "..1222222221....",
        "...1221111221...",
        "..221122221121..",
        "..211221111121..",
        ".1211111330111..",
        ".1111333333311..",
        ".11030033300311.",
        ".11031533315311.",
        ".11033133313311.",
        ".11033335333311.",
        ".41103333333014.",
        ".11110033300111.",
        "..11.2244442.1..",
        "....445555554...",
    ],
};
const COMIC: Tile = Tile {
    colors: ["2C193F", "8249AD", "CDA7ED", "FFCEAD", "FF8271", "FFF2D4"],
    rows: [
        "....22....22....",
        "..22211222122...",
        ".2111221122112..",
        ".21111121111112.",
        "..211101101112..",
        ".11103303301111.",
        ".11033333333011.",
        "..103003300301..",
        ".33003333330033.",
        ".33033344333033.",
        "..103055555301..",
        "...0300000030...",
        "...0330440330...",
        "....00333300....",
        ".....455554.....",
        "...1144454411...",
    ],
};
const SHADOW: Tile = Tile {
    colors: ["131324", "373653", "756F94", "F7E5F5", "D16692", "D7EBFC"],
    rows: [
        ".......22.......",
        "....2221122.....",
        "...2111111122...",
        "..211100001112..",
        ".21100000000112.",
        ".21100000000012.",
        ".21050000005012.",
        ".21055000055012.",
        ".11005500550011.",
        ".11000000000011.",
        "..100030030001..",
        "..100003300001..",
        ".11000044000011.",
        ".01000100100010.",
        "..110010010011..",
        "...1100000011...",
    ],
};

pub fn svg(id: &str) -> Option<String> {
    let tile = match id {
        "alice_live" => &ALICE,
        "jarvis" => &CONCIERGE,
        "cyber_demon" => &FIREFLY,
        "bro_max" => &MAX,
        "liza_soul" => &LISA,
        "standup" => &COMIC,
        "symbiote" => &SHADOW,
        _ => return None,
    };
    let mut svg = String::from(
        r#"<svg viewBox="0 0 16 16" aria-hidden="true" shape-rendering="crispEdges">"#,
    );
    for (n, color) in tile.colors.iter().enumerate() {
        let ink = b'0' + n as u8;
        let mut path = String::new();
        for (y, row) in tile.rows.iter().enumerate() {
            let bytes = row.as_bytes();
            let mut x = 0;
            while x < bytes.len() {
                if bytes[x] != ink {
                    x += 1;
                    continue;
                }
                let start = x;
                while bytes.get(x) == Some(&ink) {
                    x += 1;
                }
                let size = x - start;
                write!(path, "M{start} {y}h{size}v1h-{size}Z").ok()?;
            }
        }
        if !path.is_empty() {
            write!(svg, r##"<path fill="#{color}" d="{path}"/>"##).ok()?;
        }
    }
    svg.push_str("</svg>");
    Some(svg)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn known_tiles_have_complete_rows_and_custom_ids_never_generate_html() {
        for tile in [&ALICE, &CONCIERGE, &FIREFLY, &MAX, &LISA, &COMIC, &SHADOW] {
            for row in tile.rows {
                assert_eq!(row.len(), 16, "{row}");
                assert!(row.bytes().all(|v| matches!(v, b'.' | b'0'..=b'5')));
            }
        }
        assert!(svg("alice_live").unwrap().contains("crispEdges"));
        assert!(svg("<img onerror=alert()>").is_none());
    }
}
