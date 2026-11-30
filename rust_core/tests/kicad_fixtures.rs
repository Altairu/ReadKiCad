//! KiCad 7/8/9 形式の出力を模した fixture による回帰テスト
//! fixture は tests/fixtures/README.md に記載のとおり本リポジトリで手書きしたもの。

use std::path::PathBuf;

use readkicad_core::core::excellon::ExcellonParser;
use readkicad_core::core::gerber::GerberParser;
use readkicad_core::{load_kicad_files, RkOptions};

fn fixture(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("tests")
        .join("fixtures")
        .join(name)
}

fn assert_near(actual: f64, expected: f64, tol: f64, label: &str) {
    assert!(
        (actual - expected).abs() <= tol,
        "{}: 期待 {} に対し {} (許容 {})",
        label,
        expected,
        actual,
        tol
    );
}

#[test]
fn kicad8_edge_cuts_rectangle() {
    let (geom, warnings) =
        GerberParser::parse_file_with_warnings(fixture("kicad8_Edge_Cuts.gm1")).unwrap();
    assert!(warnings.is_empty(), "警告が出ています: {:?}", warnings);
    assert_eq!(geom.segments.len(), 4);
    let b = geom.bounds();
    assert_near(b.width(), 20.0, 0.2, "幅");
    assert_near(b.height(), 10.0, 0.2, "高さ");
}

#[test]
fn kicad9_top_copper_pad_and_track() {
    let (geom, warnings) =
        GerberParser::parse_file_with_warnings(fixture("kicad9_F_Cu.gtl")).unwrap();
    assert!(warnings.is_empty(), "警告が出ています: {:?}", warnings);
    assert!(!geom.is_empty());
    let b = geom.bounds();
    // パッド左端 104.0 から配線右端 115.0 まで (線幅 0.5 の余裕を見る)
    assert_near(b.width(), 11.0, 0.6, "幅");
    assert_near(b.height(), 1.0, 0.6, "高さ");
}

#[test]
fn kicad7_plated_drill_holes() {
    let drill = ExcellonParser::parse_file(fixture("kicad7_PTH.drl")).unwrap();
    assert_eq!(drill.holes.len(), 2);
    assert!(drill.slots.is_empty());
    for h in &drill.holes {
        assert_near(h.diameter, 0.8, 1e-6, "ドリル径");
    }
    let b = drill.bounds();
    assert_near(b.width(), 10.8, 0.01, "幅");
}

#[test]
fn kicad_fixtures_load_together_without_env_vars() {
    let paths = [
        fixture("kicad8_Edge_Cuts.gm1"),
        fixture("kicad9_F_Cu.gtl"),
        fixture("kicad7_PTH.drl"),
    ];
    let refs: Vec<&std::path::Path> = paths.iter().map(|p| p.as_path()).collect();
    let doc = load_kicad_files(&refs, &RkOptions::default()).unwrap();
    assert!(doc.warnings.is_empty());
    assert!(!doc.primitives.is_empty());
    assert!(doc.has_origin);
}
