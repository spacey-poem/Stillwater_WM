use super::*;

fn page(w: i32, h: i32) -> Image {
    let mut p = Image::new(w, h);
    p.px.fill(255);
    p
}

fn fill(p: &mut Image, r: Rect, c: [u8; 3]) {
    for y in r.y..r.bottom() {
        for px in p.row_mut(y)[r.x as usize * 4..r.right() as usize * 4].chunks_exact_mut(4) {
            px[..3].copy_from_slice(&c);
        }
    }
}

/// Something like a line of text: strokes that differ from place to place.
fn scribble(p: &mut Image, x: i32, y: i32, seed: i32) -> Rect {
    for i in 0..24 {
        let tall = 3 + (i * 7 + seed * 5) % 9;
        fill(p, Rect::new(x + i * 6, y + 12 - tall, 2 + (i + seed) % 3, tall), [20, 20, 20]);
    }
    Rect::new(x, y, 24 * 6, 12)
}

fn row(at: Rect, words: &str) -> Row {
    Row { was: -1, kind: Kind::Line, at, confidence: 90, words: words.into() }
}

#[test]
fn outlines_of_fields_and_buttons() {
    let mut p = page(900, 500);
    let border = Rect::new(100, 60, 500, 44);
    fill(&mut p, border, [200, 200, 200]);
    fill(&mut p, Rect::new(101, 61, 498, 42), [255, 255, 255]);
    fill(&mut p, Rect::new(100, 200, 120, 36), [11, 87, 208]);
    // A rule across the page, a tall panel and a picture are none.
    fill(&mut p, Rect::new(0, 300, 900, 1), [180, 180, 180]);
    fill(&mut p, Rect::new(650, 60, 200, 220), [240, 240, 240]);
    let found = boxes(p.view(), 1.0);
    assert_eq!(found.len(), 2, "{found:?}");
    assert!(same_place(found[0], border, 2) && same_place(found[1], Rect::new(100, 200, 120, 36), 1), "{found:?}");

    let words = row(Rect::new(120, 212, 80, 12), "Search");
    let rows = arranged(vec![words], &found, &[], 1.0);
    assert_eq!(rows.iter().map(|r| r.kind).collect::<Vec<_>>(), [Kind::Field, Kind::Button]);
}

#[test]
fn what_a_field_has_in_it() {
    let field = [Rect::new(100, 60, 500, 44)];
    let typed = arranged(vec![row(Rect::new(120, 74, 90, 14), "harbour"), row(Rect::new(560, 74, 12, 14), "Q")], &field, &[], 1.0);
    assert_eq!((typed.len(), typed[0].kind, typed[0].words.as_str()), (1, Kind::Field, "harbour"));
    // Not read again: it still has them.
    let later = arranged(typed.clone(), &field, &typed, 1.0);
    assert_eq!((later.len(), later[0].was, later[0].words.as_str()), (1, 0, "harbour"));
    // Many words in it don't make it a button, unless they are in the middle.
    let kind = |x: i32, w: i32| arranged(vec![row(Rect::new(x, 74, w, 14), "words")], &field, &[], 1.0)[0].kind;
    assert_eq!((kind(112, 340), kind(200, 300)), (Kind::Field, Kind::Button));
}

#[test]
fn what_changed_and_what_moved() {
    let mut was = page(800, 600);
    let mut known = Vec::new();
    for i in 0..14 {
        known.push(row(scribble(&mut was, 40 + (i * 37) % 300, 20 + i * 40, i), &format!("line {i}")));
    }
    // One line is another now: it alone is gone, and only its place is to be read.
    let mut now = was.clone();
    fill(&mut now, known[3].at.grown(1), [255, 255, 255]);
    scribble(&mut now, known[3].at.x, known[3].at.y, 77);
    let (kept, parts, dy) = carried(now.view(), was.view(), &known, Rect::default());
    assert_eq!((dy, kept.len(), parts.len()), (0, 13, 1), "{parts:?}");
    assert!(kept.iter().all(|r| r.was != 3) && !parts[0].intersect(known[3].at).empty() && parts[0].h <= 48);

    // Scrolled by 120: what is still in view is known by its place, the rest is read.
    let mut now = page(800, 600);
    for y in 0..480 {
        now.row_mut(y).copy_from_slice(was.view().row(y + 120));
    }
    scribble(&mut now, 60, 540, 50);
    let (kept, parts, dy) = carried(now.view(), was.view(), &known, Rect::default());
    assert_eq!(dy, 120);
    assert_eq!(kept.iter().map(|r| r.was).collect::<Vec<_>>(), (3..14).collect::<Vec<_>>());
    assert!(kept.iter().all(|r| r.at.y == known[r.was as usize].at.y - 120));
    assert!(parts.iter().all(|p| p.y >= 440), "{parts:?}");

    // And back up.
    let below: Vec<Row> = kept.into_iter().map(|r| Row { was: -1, ..r }).collect();
    let (kept, _, dy) = carried(was.view(), now.view(), &below, Rect::default());
    assert_eq!((dy, kept.len()), (-120, 11));

    // The same picture: nothing.
    let (kept, parts, dy) = carried(was.view(), was.view(), &known, Rect::default());
    assert_eq!((kept.len(), parts.len(), dy), (14, 0, 0));
    // A part asked for is read again all the same.
    assert_eq!(carried(was.view(), was.view(), &known, known[5].at).0.len(), 13);
}

#[test]
fn a_shade_and_a_side_that_stay() {
    // A faint shade that stays where it is, a list at the left that does too, and the page over them.
    let shaded = |by: i32| {
        let mut p = page(900, 600);
        for y in 0..600 {
            fill(&mut p, Rect::new(0, y, 900, 1), [255 - (y / 80) as u8; 3]);
        }
        for i in 0..14 {
            scribble(&mut p, 10, 10 + i * 40, i + 90);
        }
        for i in (0..40).filter(|i| (0..580).contains(&(i * 40 - by))) {
            scribble(&mut p, 300 + (i * 37) % 200, i * 40 - by, i);
        }
        p
    };
    let (a, b) = (shaded(0), shaded(410));
    assert_eq!((moved(b.view(), a.view()), moved(a.view(), b.view()), moved(a.view(), a.view())), (410, -410, 0));
    // Lines that differ only at their ends.
    let much = |by: i32| {
        let mut p = page(900, 600);
        for i in (0..40).filter(|i| (0..580).contains(&(i * 40 - by))) {
            for k in 0..3 {
                scribble(&mut p, 40 + k * 150, i * 40 - by, k);
            }
            scribble(&mut p, 500 + (i * i * 7) % 211, i * 40 - by, i * 3 + 7);
        }
        p
    };
    assert_eq!(moved(much(290).view(), much(0).view()), 290);
    // Another page altogether.
    let mut other = page(900, 600);
    for i in 0..14 {
        scribble(&mut other, 33 + i * 11, 15 + i * 41, i * 13 + 5);
    }
    assert_eq!(moved(other.view(), a.view()), 0);
}

#[test]
fn tesseracts_table() {
    let tsv = "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n\
        4\t1\t1\t1\t1\t0\t10\t10\t300\t12\t-1\t\n\
        5\t1\t1\t1\t1\t1\t10\t10\t40\t12\t96.1\tNode.js\n\
        5\t1\t1\t1\t1\t2\t55\t10\t50\t12\t94\tReleases\n\
        5\t1\t1\t1\t1\t3\t400\t10\t50\t12\t90\tAbout\n\
        5\t1\t1\t1\t2\t1\t10\t40\t9\t12\t41\tfe\n\
        5\t1\t1\t1\t3\t1\t10\t70\t9\t12\t97\t|\n\
        5\tbroken\n";
    let l = lines(words(tsv));
    assert_eq!(l.iter().map(|r| r.words.as_str()).collect::<Vec<_>>(), ["Node.js Releases", "About"]);
    assert_eq!((l[0].at, l[0].confidence), (Rect::new(10, 10, 95, 12), 95));
}

#[test]
fn an_answer_read_back() {
    let r = rows_of("-1 line 1 2 3 4 90 two words\n4 field 5 6 7 8 100 \nnonsense\n0 changed 1 1 1 1 100 \n");
    assert_eq!(r.len(), 4);
    assert_eq!((r[0].words.as_str(), r[1].kind, r[2].at.empty(), r[3].kind), ("two words", Kind::Field, true, Kind::Changed));
}

#[test]
fn made_smaller() {
    let mut p = page(1000, 500);
    fill(&mut p, Rect::new(0, 0, 500, 500), [0, 0, 0]);
    let s = smaller(&p, 100);
    assert_eq!((s.w, s.h), (100, 50));
    assert_eq!((s.view().at(20, 20)[0], s.view().at(80, 20)[0]), (0, 255));
    assert_eq!(smaller(&p, 4000).w, 1000);
}

#[test]
fn icons_by_themselves() {
    let mut p = page(600, 300);
    // Three lines (a menu button), a square with a hole, a long divider, a caret, and text that was read.
    for y in [20, 25, 30] {
        fill(&mut p, Rect::new(500, y, 16, 2), [40, 40, 40]);
    }
    fill(&mut p, Rect::new(540, 18, 16, 16), [40, 40, 40]);
    fill(&mut p, Rect::new(544, 22, 8, 8), [250, 250, 250]);
    fill(&mut p, Rect::new(0, 60, 600, 1), [40, 40, 40]);
    fill(&mut p, Rect::new(300, 100, 1, 18), [0, 0, 0]);
    let text = scribble(&mut p, 20, 200, 3);
    let found = icons(p.view(), &[row(text, "some text")], 1.0);
    assert_eq!(found.len(), 2, "{found:?}");
    assert!(same_place(found[0], Rect::new(500, 20, 16, 12), 3) || same_place(found[1], Rect::new(500, 20, 16, 12), 3), "{found:?}");
    // Lit up it is the same drawing, another one isn't.
    let mut lit = p.clone();
    fill(&mut lit, Rect::new(490, 10, 36, 32), [225, 225, 225]);
    for y in [20, 25, 30] {
        fill(&mut lit, Rect::new(500, y, 16, 2), [40, 40, 40]);
    }
    let at = Rect::new(498, 18, 20, 16);
    assert!(same_drawing(lit.view(), p.view(), at, at));
    assert!(!same_drawing(lit.view(), p.view(), at, Rect::new(538, 18, 20, 16)));
}

#[test]
fn marked_with_their_numbers() {
    let mut p = page(200, 100);
    mark(&mut p, Rect::new(100, 50, 16, 16), 14);
    assert_eq!(p.view().at(97, 60), MARK);
    let tag = Rect::new(96, 29, 26, 18);
    let white = (tag.y..tag.bottom()).flat_map(|y| (tag.x..tag.right()).map(move |x| (x, y))).filter(|&(x, y)| p.view().at(x, y) == [255; 4]).count();
    assert!(white > 60, "{white}");
    mark(&mut p, Rect::new(0, 0, 10, 10), 999);  // at the edge
}

#[test]
fn signs_everybody_knows() {
    let mut p = page(400, 100);
    for i in 0..3 {
        fill(&mut p, Rect::new(20, 20 + i * 5, 14, 2), [40, 40, 40]);
        fill(&mut p, Rect::new(60, 20 + i * 5, 3, 3), [40, 40, 40]);
        fill(&mut p, Rect::new(90 + i * 6, 25, 3, 3), [40, 40, 40]);
    }
    for i in 0..10 {
        fill(&mut p, Rect::new(130 + i, 20 + i, 2, 1), [40, 40, 40]);
        fill(&mut p, Rect::new(139 - i, 20 + i, 2, 1), [40, 40, 40]);
    }
    fill(&mut p, Rect::new(170, 26, 14, 2), [40, 40, 40]);
    fill(&mut p, Rect::new(176, 20, 2, 14), [40, 40, 40]);
    fill(&mut p, Rect::new(210, 20, 14, 14), [40, 40, 40]);
    fill(&mut p, Rect::new(212, 22, 10, 10), [255, 255, 255]);
    let found: Vec<&str> = icons(p.view(), &[], 1.0).into_iter().map(|r| (r, shape(p.view(), r))).inspect(|f| println!("{f:?}")).map(|f| f.1).collect();
    let mut sorted = found.clone();
    sorted.sort();
    assert_eq!(sorted, ["", "cross", "plus", "three dots", "three dots", "three lines"]);
}

#[test]
fn a_dark_plate_with_round_corners() {
    // A tooltip: its light words must stay apart from it once turned round.
    let mut p = page(300, 120);
    let plate = Rect::new(100, 40, 98, 31);
    fill(&mut p, plate, [50, 50, 60]);
    for (dx, dy) in (0..8).flat_map(|x| (0..8).map(move |y| (x, y))).filter(|(x, y)| (8 - x) * (8 - x) + (8 - y) * (8 - y) > 64) {
        for (x, y) in [(plate.x + dx, plate.y + dy), (plate.right() - 1 - dx, plate.y + dy), (plate.x + dx, plate.bottom() - 1 - dy), (plate.right() - 1 - dx, plate.bottom() - 1 - dy)] {
            fill(&mut p, Rect::new(x, y, 1, 1), [255, 255, 255]);
        }
    }
    fill(&mut p, Rect::new(120, 50, 40, 10), [235, 235, 235]);
    let (g, factor) = for_reading(&p, p.view().rect(), &[plate], 1.0);
    let at = |x: i32, y: i32| g.px[(y as f64 * factor) as usize * g.w as usize + (x as f64 * factor) as usize] as i32;
    assert!(at(110, 55) - at(140, 55) > 150, "{} {}", at(110, 55), at(140, 55));
}

#[test]
fn a_search_field_with_round_ends_and_a_button() {
    let mut p = page(800, 200);
    // (outline 1 px, ends half circles)
    let mut pill = |b: Rect, line: [u8; 3], in_it: [u8; 3]| {
        let half = b.h as f64 / 2.0;
        for y in 0..b.h {
            let edge = |r: f64| r - (r * r - (y as f64 + 0.5 - half).powi(2)).max(0.0).sqrt() + (half - r);
            let (o, i) = (edge(half).round() as i32, edge(half - 1.0).round() as i32);
            fill(&mut p, Rect::new(b.x + o, b.y + y, b.w - 2 * o, 1), line);
            if y > 0 && y < b.h - 1 {
                fill(&mut p, Rect::new(b.x + i, b.y + y, b.w - 2 * i, 1), in_it);
            }
        }
    };
    pill(Rect::new(60, 60, 688, 52), [200, 200, 205], [255, 255, 255]);
    pill(Rect::new(640, 68, 96, 36), [230, 230, 240], [235, 235, 245]);
    let found = boxes(p.view(), 1.0);
    let rows = arranged(vec![row(Rect::new(560, 78, 30, 14), "fe."), row(Rect::new(670, 78, 50, 14), "AI Mode")], &found, &[], 1.0);
    let field = rows.iter().find(|r| r.kind == Kind::Field).unwrap_or_else(|| panic!("{found:?} {rows:?}"));
    assert!(field.words.is_empty() && field.at.w > 600, "{field:?}");
    assert!(rows.iter().any(|r| r.kind == Kind::Button && r.words == "AI Mode"), "{rows:?}");
    // The two dividers of a menu, whose own sides go on.
    let mut m = page(400, 300);
    fill(&mut m, Rect::new(50, 20, 230, 260), [200, 200, 200]);
    fill(&mut m, Rect::new(51, 21, 228, 258), [255, 255, 255]);
    fill(&mut m, Rect::new(65, 120, 200, 1), [220, 220, 220]);
    fill(&mut m, Rect::new(65, 166, 200, 1), [220, 220, 220]);
    assert_eq!(boxes(m.view(), 1.0), []);
}

#[test]
fn a_banner_with_light_words() {
    // From side to side, a dark button on it: both are turned round, once.
    let mut p = page(900, 400);
    let banner = Rect::new(0, 100, 900, 160);
    fill(&mut p, banner, [200, 0, 0]);
    (0..10).for_each(|i| fill(&mut p, Rect::new(98 + i * 24, 150, 8, 40), [255, 255, 255]));
    fill(&mut p, Rect::new(600, 160, 120, 40), [30, 30, 30]);
    fill(&mut p, Rect::new(630, 175, 50, 10), [240, 240, 240]);
    let found = plates(p.view(), 1.0);
    assert_eq!(found, [banner]);
    assert!(!boxes(p.view(), 1.0).contains(&banner));
    let all: Vec<Rect> = found.into_iter().chain(boxes(p.view(), 1.0)).collect();
    let (g, factor) = for_reading(&p, p.view().rect(), &all, 1.0);
    let at = |x: i32, y: i32| g.px[(y as f64 * factor) as usize * g.w as usize + (x as f64 * factor) as usize] as i32;
    assert!(at(500, 240) > 200 && at(100, 170) < 60, "{} {}", at(500, 240), at(100, 170));
    assert!(at(610, 165) - at(650, 180) > 120, "{} {}", at(610, 165), at(650, 180));
}

#[test]
fn pieces_of_one_line() {
    // As tesseract has monospaced text; the next column and the next line stay apart.
    let all = joined(vec![row(Rect::new(0, 20, 60, 14), "Day 40:"), row(Rect::new(150, 21, 12, 13), "4,"), row(Rect::new(70, 20, 70, 14), "wind"), row(Rect::new(0, 42, 60, 14), "Day 41:"), row(Rect::new(300, 20, 50, 14), "Ctrl+N")]);
    let said: Vec<&str> = all.iter().map(|r| r.words.as_str()).collect();
    assert_eq!(said, ["Day 40: wind 4,", "Ctrl+N", "Day 41:"]);
}
