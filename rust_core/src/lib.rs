//! NCVC KiCad アドイン用 C ABI およびファイル変換ロジック

pub mod core;

use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::panic::{self, AssertUnwindSafe};
use std::path::Path;

use crate::core::copper::{generate_copper_contours, generate_isolation_contours};
use crate::core::edge::{generate_edge_cuts_paths, EdgeCutMode, EdgeGapMode};
use crate::core::excellon::ExcellonParser;
use crate::core::gbrjob::parse_gbrjob_file;
use crate::core::geometry::{Bounds, DrillData, Geometry, Point2};
use crate::core::gerber::GerberParser;
use crate::core::mirror::{mirror_drill_data, mirror_geometry, MirrorAxis};
pub use crate::core::nci::{
    export_nci_and_ncl, export_nci_and_ncl_with_prefix, render_copper_nci, render_drill_nci,
    render_edge_nci, render_layers_ncl, render_layers_ncl_with_prefix, sort_and_dedup_layers,
    RkCuttingParams,
};

pub const RK_PRIM_POINT: i32 = 0;
pub const RK_PRIM_LINE: i32 = 1;
pub const RK_PRIM_CIRCLE: i32 = 2;
pub const RK_PRIM_ARC: i32 = 3;

pub const RK_MIRROR_NONE: i32 = 0;
pub const RK_MIRROR_X_COORD: i32 = 1; // 左右反転 (X座標反転 = Y軸対称)
pub const RK_MIRROR_Y_COORD: i32 = 2; // 上下反転 (Y座標反転 = X軸対称)

pub const RK_EDGE_RAW: i32 = 0;
pub const RK_EDGE_ON_PATH: i32 = 1;
pub const RK_EDGE_OUTSIDE: i32 = 2;
pub const RK_EDGE_INSIDE: i32 = 3;

pub const RK_GAP_NONE: i32 = 0;
pub const RK_GAP_TOP_BOTTOM: i32 = 1;
pub const RK_GAP_LEFT_RIGHT: i32 = 2;
pub const RK_GAP_FOUR_SIDES: i32 = 3;

pub const RK_FILE_AUTO: i32 = 0;
pub const RK_FILE_COPPER: i32 = 1;
pub const RK_FILE_EDGE: i32 = 2;
pub const RK_FILE_DRILL: i32 = 3;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct RkInputFile {
    pub path_utf8: *const c_char,
    pub kind: i32,
}

pub struct InputFileSpec<'a> {
    pub path: &'a Path,
    pub kind: i32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct RkOptions {
    pub mirror_axis: i32,
    pub isolation_enabled: i32,
    pub tool_diameter: f64,
    pub isolation_passes: i32,
    pub isolation_overlap: f64,
    pub simplify_tolerance: f64,
    pub drill_as_points: i32,
    pub auto_origin: i32,
    pub edge_cut_mode: i32,
    pub edge_tool_diameter: f64,
    pub edge_margin: f64,
    pub edge_gap_mode: i32,
    pub edge_gap_size: f64,
    /// この径以上の丸穴をエンドミル加工へ振り分ける (0 以下で無効)
    pub mill_hole_min_diameter: f64,
}

impl Default for RkOptions {
    fn default() -> Self {
        Self {
            mirror_axis: RK_MIRROR_NONE,
            isolation_enabled: 0,
            tool_diameter: 0.1,
            isolation_passes: 1,
            isolation_overlap: 0.25,
            simplify_tolerance: 0.005,
            drill_as_points: 0,
            auto_origin: 1,
            edge_cut_mode: RK_EDGE_RAW,
            edge_tool_diameter: 1.0,
            edge_margin: 0.0,
            edge_gap_mode: RK_GAP_NONE,
            edge_gap_size: 2.0,
            mill_hole_min_diameter: 0.0,
        }
    }
}

#[no_mangle]
pub extern "C" fn rk_default_options() -> RkOptions {
    RkOptions::default()
}

#[no_mangle]
pub extern "C" fn rk_default_cutting_params() -> RkCuttingParams {
    RkCuttingParams::default()
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct RkPrimitive {
    pub kind: i32,
    pub layer: [c_char; 64],
    pub x1: f64,
    pub y1: f64,
    pub x2: f64,
    pub y2: f64,
    pub r: f64,
    pub start_deg: f64,
    pub end_deg: f64,
}

#[repr(C)]
pub struct RkDocument {
    pub primitives: *mut RkPrimitive,
    pub count: usize,
    pub capacity: usize,
    pub origin_x: f64,
    pub origin_y: f64,
    pub has_origin: i32,
    pub warnings_utf8: *mut c_char,
}

pub struct ConvertedDoc {
    pub primitives: Vec<RkPrimitive>,
    pub origin_x: f64,
    pub origin_y: f64,
    pub has_origin: bool,
    pub warnings: Vec<String>,
}

/// レイヤ名を固定長 64 バイトの C 文字列配列へ格納する
fn make_layer_buf(name: &str) -> [c_char; 64] {
    let mut buf = [0 as c_char; 64];
    let bytes = name.as_bytes();
    let copy_len = bytes.len().min(63);
    for i in 0..copy_len {
        buf[i] = bytes[i] as c_char;
    }
    buf
}

fn make_point(layer: &str, x: f64, y: f64) -> RkPrimitive {
    RkPrimitive {
        kind: RK_PRIM_POINT,
        layer: make_layer_buf(layer),
        x1: x,
        y1: y,
        x2: 0.0,
        y2: 0.0,
        r: 0.0,
        start_deg: 0.0,
        end_deg: 0.0,
    }
}

fn make_line(layer: &str, x1: f64, y1: f64, x2: f64, y2: f64) -> RkPrimitive {
    RkPrimitive {
        kind: RK_PRIM_LINE,
        layer: make_layer_buf(layer),
        x1,
        y1,
        x2,
        y2,
        r: 0.0,
        start_deg: 0.0,
        end_deg: 0.0,
    }
}

fn make_circle(layer: &str, cx: f64, cy: f64, r: f64) -> RkPrimitive {
    RkPrimitive {
        kind: RK_PRIM_CIRCLE,
        layer: make_layer_buf(layer),
        x1: cx,
        y1: cy,
        x2: 0.0,
        y2: 0.0,
        r,
        start_deg: 0.0,
        end_deg: 0.0,
    }
}

fn make_arc(layer: &str, cx: f64, cy: f64, r: f64, start_deg: f64, end_deg: f64) -> RkPrimitive {
    RkPrimitive {
        kind: RK_PRIM_ARC,
        layer: make_layer_buf(layer),
        x1: cx,
        y1: cy,
        x2: 0.0,
        y2: 0.0,
        r,
        start_deg,
        end_deg,
    }
}

/// 角度を 0 以上 360 未満の度数法へ正規化する
fn normalize_deg(rad: f64) -> f64 {
    let mut deg = rad.to_degrees() % 360.0;
    if deg < 0.0 {
        deg += 360.0;
    }
    deg
}

/// 連続した点列（開パスまたは閉パス）を線分列へ変換する
fn push_polyline_points(
    out: &mut Vec<RkPrimitive>,
    bounds: &mut Bounds,
    layer: &str,
    pts: &[Point2],
) {
    if pts.len() < 2 {
        return;
    }
    for i in 0..pts.len() - 1 {
        let p1 = pts[i];
        let p2 = pts[i + 1];
        if p1.distance_to(&p2) <= 1e-6 {
            continue;
        }
        bounds.expand_point(p1);
        bounds.expand_point(p2);
        out.push(make_line(layer, p1.x, p1.y, p2.x, p2.y));
    }
}

/// 始終点が一致した閉ループ点列（最後の点は最初の点と同一）を線分列へ変換する
fn push_closed_loop_points(
    out: &mut Vec<RkPrimitive>,
    bounds: &mut Bounds,
    layer: &str,
    pts: &[Point2],
) {
    push_polyline_points(out, bounds, layer, pts);
}

/// 閉じていない頂点列を閉ループ線分プリミティブ列へ変換する
fn push_closed_contour(
    out: &mut Vec<RkPrimitive>,
    bounds: &mut Bounds,
    layer: &str,
    pts: &[[f64; 2]],
) {
    if pts.len() < 2 {
        return;
    }
    for i in 0..pts.len() {
        let p1 = pts[i];
        let p2 = pts[(i + 1) % pts.len()];
        let dx = p2[0] - p1[0];
        let dy = p2[1] - p1[1];
        if (dx * dx + dy * dy).sqrt() <= 1e-6 {
            continue;
        }
        bounds.expand_point(Point2::new(p1[0], p1[1]));
        bounds.expand_point(Point2::new(p2[0], p2[1]));
        out.push(make_line(layer, p1[0], p1[1], p2[0], p2[1]));
    }
}

/// 外形ガーバー用の変換処理
fn convert_edge_cuts(
    geometry: &Geometry,
    layer: &str,
    out: &mut Vec<RkPrimitive>,
    bounds: &mut Bounds,
) {
    for seg in &geometry.segments {
        if seg.start.distance_to(&seg.end) <= 1e-6 {
            continue;
        }
        bounds.expand_point(seg.start);
        bounds.expand_point(seg.end);
        out.push(make_line(layer, seg.start.x, seg.start.y, seg.end.x, seg.end.y));
    }

    for arc in &geometry.arcs {
        let r = arc.center.distance_to(&arc.start);
        if r <= 1e-6 {
            continue;
        }
        bounds.expand_circle(arc.center, r);

        if arc.start.distance_to(&arc.end) < 1e-4 {
            out.push(make_circle(layer, arc.center.x, arc.center.y, r));
        } else {
            let s_deg = normalize_deg((arc.start.y - arc.center.y).atan2(arc.start.x - arc.center.x));
            let e_deg = normalize_deg((arc.end.y - arc.center.y).atan2(arc.end.x - arc.center.x));
            // NCVC の CDXFarc は反時計回りを基準とするため、時計回りの場合は開始角と終了角を入れ替える
            let (sq, eq) = if arc.clockwise { (e_deg, s_deg) } else { (s_deg, e_deg) };
            out.push(make_arc(layer, arc.center.x, arc.center.y, r, sq, eq));
        }
    }

    for c in &geometry.circles {
        if c.radius <= 1e-6 {
            continue;
        }
        bounds.expand_circle(c.center, c.radius);
        out.push(make_circle(layer, c.center.x, c.center.y, c.radius));
    }

    for poly in &geometry.polygons {
        let pts: Vec<[f64; 2]> = poly.points.iter().map(|p| [p.x, p.y]).collect();
        push_closed_contour(out, bounds, layer, &pts);
    }
}

/// 銅箔ガーバー用の変換処理（アイソレーション生成・線分間引き対応）
fn convert_copper(
    geometry: &Geometry,
    base_layer: &str,
    opts: &RkOptions,
    out: &mut Vec<RkPrimitive>,
    bounds: &mut Bounds,
) {
    let tol = opts.simplify_tolerance.max(0.0);
    let (layer_name, contours) = if opts.isolation_enabled != 0 && opts.tool_diameter > 1e-5 {
        let passes = opts.isolation_passes.max(1) as usize;
        let contours = generate_isolation_contours(
            geometry,
            opts.tool_diameter,
            passes,
            opts.isolation_overlap,
            0.05,
            tol,
        );
        (format!("{}_Iso", base_layer), contours)
    } else {
        let contours = generate_copper_contours(geometry, 0.05, tol);
        (base_layer.to_string(), contours)
    };

    for loop_pts in contours {
        push_closed_loop_points(out, bounds, &layer_name, &loop_pts);
    }
}

fn convert_drill(drill: &DrillData, opts: &RkOptions, out: &mut Vec<RkPrimitive>, bounds: &mut Bounds) {
    for hole in &drill.holes {
        if hole.diameter <= 1e-6 {
            continue;
        }
        let r = hole.diameter * 0.5;
        // 大径穴は外形用エンドミルの内側オフセット円として Mill_Hole レイヤへ振り分ける
        if opts.mill_hole_min_diameter > 1e-6 && hole.diameter >= opts.mill_hole_min_diameter {
            let tool_dia = if opts.edge_tool_diameter > 1e-5 {
                opts.edge_tool_diameter
            } else {
                1.0
            };
            let mill_r = r - tool_dia * 0.5;
            if mill_r > 1e-6 {
                bounds.expand_circle(hole.position, r);
                out.push(make_circle("Mill_Hole", hole.position.x, hole.position.y, mill_r));
                continue;
            }
        }
        let layer = format!("Drill_D{:.2}", hole.diameter);
        bounds.expand_circle(hole.position, r);
        if opts.drill_as_points != 0 {
            out.push(make_point(&layer, hole.position.x, hole.position.y));
        } else {
            out.push(make_circle(&layer, hole.position.x, hole.position.y, r));
        }
    }
    for slot in &drill.slots {
        if slot.start.distance_to(&slot.end) <= 1e-6 {
            continue;
        }
        let r = slot.diameter * 0.5;
        let layer = format!("Slot_D{:.2}", slot.diameter);
        bounds.expand_circle(slot.start, r);
        bounds.expand_circle(slot.end, r);
        out.push(make_line(&layer, slot.start.x, slot.start.y, slot.end.x, slot.end.y));
    }
}

fn is_edge_cuts_file(path: &Path) -> bool {
    let ext_lower = path
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_lowercase();
    let file_lower = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_lowercase();

    file_lower.contains("edge_cuts")
        || file_lower.contains("edge.cuts")
        || file_lower.contains("outline")
        || file_lower.contains("boardoutline")
        || file_lower.contains("profile")
        || ext_lower == "gm1"
        || ext_lower == "gko"
}

/// 銅箔レイヤ名をファイル名・拡張子から推定する
fn infer_copper_layer_name(path: &Path) -> &'static str {
    let file_lower = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_lowercase();
    let ext_lower = path
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_lowercase();

    if file_lower.contains("b_cu")
        || file_lower.contains("b.cu")
        || file_lower.contains("cubottom")
        || file_lower.contains("bottom")
        || ext_lower == "gbl"
    {
        "B_Cu"
    } else if file_lower.contains("f_cu")
        || file_lower.contains("f.cu")
        || file_lower.contains("cutop")
        || file_lower.contains("top")
        || ext_lower == "gtl"
    {
        "F_Cu"
    } else {
        "Copper"
    }
}

/// Gerber X2 の TF.FileFunction から判別したレイヤ種別
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum X2Function {
    CopperTop,
    CopperBottom,
    Profile,
    Unknown,
}

/// TF.FileFunction の値 (例: "Copper,L1,Top") を種別へ変換する
fn parse_x2_file_function(content: &str) -> X2Function {
    for raw in content.split(['%', '*']) {
        let s = raw.trim();
        let Some(rest) = s.strip_prefix("TF.FileFunction,") else {
            continue;
        };
        let fields: Vec<String> = rest.split(',').map(|f| f.trim().to_lowercase()).collect();
        return match fields.first().map(String::as_str) {
            Some("profile") => X2Function::Profile,
            Some("copper") => match fields.last().map(String::as_str) {
                Some("top") => X2Function::CopperTop,
                Some("bot") => X2Function::CopperBottom,
                _ => X2Function::Unknown,
            },
            _ => X2Function::Unknown,
        };
    }
    X2Function::Unknown
}

fn read_x2_file_function(path: &Path) -> X2Function {
    match std::fs::read(path) {
        Ok(bytes) => parse_x2_file_function(&String::from_utf8_lossy(&bytes)),
        Err(_) => X2Function::Unknown,
    }
}

enum ParsedInput {
    Edge(Geometry),
    Copper { layer: &'static str, geometry: Geometry },
    Drill(DrillData),
}

/// 複数の KiCad 出力ファイル（ガーバー / Excellon ドリル）を種別指定付きで一括読み込みして統合変換する
pub fn load_kicad_inputs(inputs: &[InputFileSpec], opts: &RkOptions) -> Result<ConvertedDoc, String> {
    if inputs.is_empty() {
        return Err("入力ファイルが指定されていません。".to_string());
    }

    let mut parsed_items = Vec::with_capacity(inputs.len());
    let mut edge_bounds = Bounds::empty();
    let mut total_bounds = Bounds::empty();
    let mut warnings = Vec::new();

    for spec in inputs {
        let path = spec.path;
        let file_name = path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("unknown");
        let ext_lower = path
            .extension()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .to_lowercase();

        match spec.kind {
            RK_FILE_DRILL => {
                let drill = ExcellonParser::parse_file(path)?;
                total_bounds.merge(&drill.bounds());
                parsed_items.push(ParsedInput::Drill(drill));
            }
            RK_FILE_EDGE => {
                let (geometry, file_warnings) = GerberParser::parse_file_with_warnings(path)?;
                for w in file_warnings {
                    warnings.push(format!("[{}] {}", file_name, w));
                }
                let b = geometry.bounds();
                total_bounds.merge(&b);
                edge_bounds.merge(&b);
                parsed_items.push(ParsedInput::Edge(geometry));
            }
            RK_FILE_COPPER => {
                let (geometry, file_warnings) = GerberParser::parse_file_with_warnings(path)?;
                for w in file_warnings {
                    warnings.push(format!("[{}] {}", file_name, w));
                }
                let b = geometry.bounds();
                total_bounds.merge(&b);
                let layer = infer_copper_layer_name(path);
                parsed_items.push(ParsedInput::Copper { layer, geometry });
            }
            _ => {
                if ext_lower == "drl" || ext_lower == "xln" || ext_lower == "exc" {
                    let drill = ExcellonParser::parse_file(path)?;
                    total_bounds.merge(&drill.bounds());
                    parsed_items.push(ParsedInput::Drill(drill));
                } else {
                    let (geometry, file_warnings) = GerberParser::parse_file_with_warnings(path)?;
                    for w in file_warnings {
                        warnings.push(format!("[{}] {}", file_name, w));
                    }
                    let b = geometry.bounds();
                    total_bounds.merge(&b);
                    let name_layer = infer_copper_layer_name(path);
                    // ファイル名で判別できない場合のみ Gerber X2 の TF.FileFunction を参照する
                    let x2 = if !is_edge_cuts_file(path) && name_layer == "Copper" {
                        read_x2_file_function(path)
                    } else {
                        X2Function::Unknown
                    };
                    if is_edge_cuts_file(path) || x2 == X2Function::Profile {
                        edge_bounds.merge(&b);
                        parsed_items.push(ParsedInput::Edge(geometry));
                    } else {
                        let layer = match x2 {
                            X2Function::CopperTop => "F_Cu",
                            X2Function::CopperBottom => "B_Cu",
                            _ => name_layer,
                        };
                        parsed_items.push(ParsedInput::Copper { layer, geometry });
                    }
                }
            }
        }
    }

    // 外形が存在すれば外形のバウンディングボックスを基準にし、なければ全体のバウンディングボックスを用いる
    let ref_bounds = if edge_bounds.is_valid() {
        edge_bounds
    } else {
        total_bounds
    };

    let (mirror_axis, mirror_ref) = match opts.mirror_axis {
        RK_MIRROR_X_COORD => {
            let cx = if ref_bounds.is_valid() {
                (ref_bounds.min_x + ref_bounds.max_x) * 0.5
            } else {
                0.0
            };
            (MirrorAxis::Y, cx)
        }
        RK_MIRROR_Y_COORD => {
            let cy = if ref_bounds.is_valid() {
                (ref_bounds.min_y + ref_bounds.max_y) * 0.5
            } else {
                0.0
            };
            (MirrorAxis::X, cy)
        }
        _ => (MirrorAxis::None, 0.0),
    };

    let mut primitives = Vec::new();
    let mut out_edge_bounds = Bounds::empty();
    let mut out_total_bounds = Bounds::empty();

    for item in parsed_items {
        match item {
            ParsedInput::Edge(geom) => {
                let g = mirror_geometry(&geom, mirror_axis, mirror_ref);
                if opts.edge_cut_mode == RK_EDGE_RAW
                    && opts.edge_margin <= 1e-6
                    && opts.edge_gap_mode == RK_GAP_NONE
                {
                    convert_edge_cuts(&g, "Edge_Cuts", &mut primitives, &mut out_edge_bounds);
                } else {
                    let mode = match opts.edge_cut_mode {
                        RK_EDGE_ON_PATH => EdgeCutMode::OnPath,
                        RK_EDGE_OUTSIDE => EdgeCutMode::Outside,
                        RK_EDGE_INSIDE => EdgeCutMode::Inside,
                        _ => EdgeCutMode::Raw,
                    };
                    let gap_mode = match opts.edge_gap_mode {
                        RK_GAP_TOP_BOTTOM => EdgeGapMode::TopBottom,
                        RK_GAP_LEFT_RIGHT => EdgeGapMode::LeftRight,
                        RK_GAP_FOUR_SIDES => EdgeGapMode::FourSides,
                        _ => EdgeGapMode::None,
                    };
                    let tool_dia = if opts.edge_tool_diameter > 1e-5 {
                        opts.edge_tool_diameter
                    } else {
                        1.0
                    };
                    let paths = generate_edge_cuts_paths(
                        &g,
                        mode,
                        tool_dia,
                        opts.edge_margin.max(0.0),
                        gap_mode,
                        opts.edge_gap_size.max(0.0),
                        0.05,
                        opts.simplify_tolerance.max(0.0),
                    );
                    for path in paths {
                        push_polyline_points(&mut primitives, &mut out_edge_bounds, "Edge_Cuts", &path);
                    }
                }
            }
            ParsedInput::Copper { layer, geometry } => {
                let g = mirror_geometry(&geometry, mirror_axis, mirror_ref);
                convert_copper(&g, layer, opts, &mut primitives, &mut out_total_bounds);
            }
            ParsedInput::Drill(drill) => {
                let d = mirror_drill_data(&drill, mirror_axis, mirror_ref);
                convert_drill(&d, opts, &mut primitives, &mut out_total_bounds);
            }
        }
    }

    if out_edge_bounds.is_valid() {
        out_total_bounds.merge(&out_edge_bounds);
    }

    if primitives.is_empty() {
        return Err("変換可能な図形データが見つかりませんでした。".to_string());
    }

    let (origin_x, origin_y) = if opts.auto_origin != 0 {
        let org_bounds = if out_edge_bounds.is_valid() {
            out_edge_bounds
        } else {
            out_total_bounds
        };
        if org_bounds.is_valid() {
            (org_bounds.min_x, org_bounds.min_y)
        } else {
            (0.0, 0.0)
        }
    } else {
        (0.0, 0.0)
    };

    Ok(ConvertedDoc {
        primitives,
        origin_x,
        origin_y,
        has_origin: true,
        warnings,
    })
}

/// 複数の KiCad 出力ファイル（ガーバー / Excellon ドリル）を自動判別で一括読み込みして統合変換する
pub fn load_kicad_files(paths: &[&Path], opts: &RkOptions) -> Result<ConvertedDoc, String> {
    let specs: Vec<InputFileSpec> = paths
        .iter()
        .map(|&p| InputFileSpec {
            path: p,
            kind: RK_FILE_AUTO,
        })
        .collect();
    load_kicad_inputs(&specs, opts)
}

/// 単一ファイルの読み込みラッパー
pub fn load_kicad_file(path: &Path) -> Result<ConvertedDoc, String> {
    load_kicad_files(&[path], &RkOptions::default())
}

unsafe fn write_err(err_buf: *mut c_char, err_buf_len: usize, msg: &str) {
    if err_buf.is_null() || err_buf_len == 0 {
        return;
    }
    let max_bytes = err_buf_len - 1;
    let mut copy_len = msg.len().min(max_bytes);
    while copy_len > 0 && !msg.is_char_boundary(copy_len) {
        copy_len -= 1;
    }
    std::ptr::copy_nonoverlapping(msg.as_bytes().as_ptr() as *const c_char, err_buf, copy_len);
    *err_buf.add(copy_len) = 0;
}

unsafe fn finish_doc_result(
    result: Result<ConvertedDoc, String>,
    out_doc: *mut RkDocument,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    match result {
        Ok(mut doc) => {
            let ptr = doc.primitives.as_mut_ptr();
            let count = doc.primitives.len();
            let capacity = doc.primitives.capacity();
            std::mem::forget(doc.primitives);

            let warnings_utf8 = if doc.warnings.is_empty() {
                std::ptr::null_mut()
            } else {
                let joined = doc.warnings.join("\n").replace('\0', "");
                match CString::new(joined) {
                    Ok(cs) => cs.into_raw(),
                    Err(_) => std::ptr::null_mut(),
                }
            };

            *out_doc = RkDocument {
                primitives: ptr,
                count,
                capacity,
                origin_x: doc.origin_x,
                origin_y: doc.origin_y,
                has_origin: if doc.has_origin { 1 } else { 0 },
                warnings_utf8,
            };
            1
        }
        Err(msg) => {
            write_err(err_buf, err_buf_len, &msg);
            0
        }
    }
}

/// 種別指定付きで複数の KiCad 関連ファイルを読み込み、C 側へプリミティブ配列を返す
#[no_mangle]
pub unsafe extern "C" fn rk_load_inputs(
    inputs: *const RkInputFile,
    input_count: usize,
    options: *const RkOptions,
    out_doc: *mut RkDocument,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    if inputs.is_null() || input_count == 0 || out_doc.is_null() {
        write_err(err_buf, err_buf_len, "Invalid pointer or empty input list.");
        return 0;
    }

    *out_doc = RkDocument {
        primitives: std::ptr::null_mut(),
        count: 0,
        capacity: 0,
        origin_x: 0.0,
        origin_y: 0.0,
        has_origin: 0,
        warnings_utf8: std::ptr::null_mut(),
    };

    let opts = if options.is_null() {
        RkOptions::default()
    } else {
        *options
    };

    let result = panic::catch_unwind(AssertUnwindSafe(|| -> Result<ConvertedDoc, String> {
        let raw_inputs = std::slice::from_raw_parts(inputs, input_count);
        let mut owned: Vec<(String, i32)> = Vec::with_capacity(input_count);
        for item in raw_inputs {
            if item.path_utf8.is_null() {
                return Err("Null path pointer encountered.".to_string());
            }
            let s = CStr::from_ptr(item.path_utf8)
                .to_str()
                .map_err(|_| "ファイルパスの UTF-8 変換に失敗しました。".to_string())?;
            if !s.is_empty() {
                owned.push((s.to_string(), item.kind));
            }
        }
        let specs: Vec<InputFileSpec> = owned
            .iter()
            .map(|(s, kind)| InputFileSpec {
                path: Path::new(s.as_str()),
                kind: *kind,
            })
            .collect();
        load_kicad_inputs(&specs, &opts)
    }));

    match result {
        Ok(res) => finish_doc_result(res, out_doc, err_buf, err_buf_len),
        Err(_) => {
            write_err(err_buf, err_buf_len, "Unexpected panic in rust_core.");
            0
        }
    }
}

/// 複数の KiCad 関連ファイルをオプション付きで読み込み、C 側へプリミティブ配列を返す
#[no_mangle]
pub unsafe extern "C" fn rk_load_files(
    paths_utf8: *const *const c_char,
    path_count: usize,
    options: *const RkOptions,
    out_doc: *mut RkDocument,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    if paths_utf8.is_null() || path_count == 0 || out_doc.is_null() {
        write_err(err_buf, err_buf_len, "Invalid pointer or empty path list.");
        return 0;
    }
    let raw_ptrs = std::slice::from_raw_parts(paths_utf8, path_count);
    let specs: Vec<RkInputFile> = raw_ptrs
        .iter()
        .map(|&p| RkInputFile {
            path_utf8: p,
            kind: RK_FILE_AUTO,
        })
        .collect();
    rk_load_inputs(
        specs.as_ptr(),
        specs.len(),
        options,
        out_doc,
        err_buf,
        err_buf_len,
    )
}

/// 単一 KiCad ファイルを既定オプションで読み込む
#[no_mangle]
pub unsafe extern "C" fn rk_load_file(
    path_utf8: *const c_char,
    out_doc: *mut RkDocument,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    if path_utf8.is_null() {
        write_err(err_buf, err_buf_len, "Invalid pointer argument.");
        return 0;
    }
    let ptrs = [path_utf8];
    rk_load_files(
        ptrs.as_ptr(),
        1,
        std::ptr::null(),
        out_doc,
        err_buf,
        err_buf_len,
    )
}

/// `rk_load_file` / `rk_load_files` が確保したプリミティブ配列を解放する
#[no_mangle]
pub unsafe extern "C" fn rk_free_document(doc: *mut RkDocument) {
    if doc.is_null() {
        return;
    }
    let d = &mut *doc;
    if !d.primitives.is_null() && d.capacity > 0 {
        drop(Vec::from_raw_parts(d.primitives, d.count, d.capacity));
    }
    if !d.warnings_utf8.is_null() {
        drop(CString::from_raw(d.warnings_utf8));
    }
    d.primitives = std::ptr::null_mut();
    d.count = 0;
    d.capacity = 0;
    d.warnings_utf8 = std::ptr::null_mut();
}

/// 切削条件テンプレート (.nci) およびレイヤ対応表 (.ncl) をプレフィックス付きで指定フォルダへ書き出す
#[no_mangle]
pub unsafe extern "C" fn rk_export_nci_files_ex(
    output_dir_utf8: *const c_char,
    ncl_name_utf8: *const c_char,
    file_prefix_utf8: *const c_char,
    layers_utf8: *const *const c_char,
    layer_count: usize,
    params: *const RkCuttingParams,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    if output_dir_utf8.is_null() {
        write_err(err_buf, err_buf_len, "Invalid output directory pointer.");
        return 0;
    }

    let cutting_params = if params.is_null() {
        RkCuttingParams::default()
    } else {
        *params
    };

    let result = panic::catch_unwind(AssertUnwindSafe(|| -> Result<(), String> {
        let dir_str = CStr::from_ptr(output_dir_utf8)
            .to_str()
            .map_err(|_| "出力先フォルダの UTF-8 変換に失敗しました。".to_string())?;
        let ncl_str = if ncl_name_utf8.is_null() {
            ""
        } else {
            CStr::from_ptr(ncl_name_utf8)
                .to_str()
                .map_err(|_| "NCL ファイル名の UTF-8 変換に失敗しました。".to_string())?
        };
        let prefix_str = if file_prefix_utf8.is_null() {
            ""
        } else {
            CStr::from_ptr(file_prefix_utf8)
                .to_str()
                .map_err(|_| "ファイルプレフィックスの UTF-8 変換に失敗しました。".to_string())?
        };

        let mut layers = Vec::new();
        if !layers_utf8.is_null() && layer_count > 0 {
            let ptrs = std::slice::from_raw_parts(layers_utf8, layer_count);
            for &p in ptrs {
                if !p.is_null() {
                    if let Ok(s) = CStr::from_ptr(p).to_str() {
                        if !s.is_empty() {
                            layers.push(s.to_string());
                        }
                    }
                }
            }
        }

        export_nci_and_ncl_with_prefix(
            Path::new(dir_str),
            ncl_str,
            &layers,
            &cutting_params,
            prefix_str,
        )
    }));

    match result {
        Ok(Ok(())) => 1,
        Ok(Err(msg)) => {
            write_err(err_buf, err_buf_len, &msg);
            0
        }
        Err(_) => {
            write_err(err_buf, err_buf_len, "Unexpected panic in rk_export_nci_files_ex.");
            0
        }
    }
}

/// 切削条件テンプレート (.nci) およびレイヤ対応表 (.ncl) を指定フォルダへ書き出す
#[no_mangle]
pub unsafe extern "C" fn rk_export_nci_files(
    output_dir_utf8: *const c_char,
    ncl_name_utf8: *const c_char,
    layers_utf8: *const *const c_char,
    layer_count: usize,
    params: *const RkCuttingParams,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    rk_export_nci_files_ex(
        output_dir_utf8,
        ncl_name_utf8,
        std::ptr::null(),
        layers_utf8,
        layer_count,
        params,
        err_buf,
        err_buf_len,
    )
}

#[repr(C)]
pub struct RkGbrJobInfo {
    pub copper_top: [c_char; 260],
    pub copper_bottom: [c_char; 260],
    pub profile: [c_char; 260],
    pub board_thickness_mm: f64,
    pub has_board_thickness: i32,
}

fn copy_str_to_buf<const N: usize>(s: &str) -> [c_char; N] {
    let mut buf = [0 as c_char; N];
    let bytes = s.as_bytes();
    let copy_len = bytes.len().min(N - 1);
    for i in 0..copy_len {
        buf[i] = bytes[i] as c_char;
    }
    buf
}

#[no_mangle]
pub unsafe extern "C" fn rk_parse_gbrjob(
    path_utf8: *const c_char,
    out_info: *mut RkGbrJobInfo,
    err_buf: *mut c_char,
    err_buf_len: usize,
) -> i32 {
    if path_utf8.is_null() || out_info.is_null() {
        write_err(err_buf, err_buf_len, "Invalid pointer argument.");
        return 0;
    }
    *out_info = RkGbrJobInfo {
        copper_top: [0; 260],
        copper_bottom: [0; 260],
        profile: [0; 260],
        board_thickness_mm: 0.0,
        has_board_thickness: 0,
    };

    let result = panic::catch_unwind(AssertUnwindSafe(|| {
        let s = CStr::from_ptr(path_utf8)
            .to_str()
            .map_err(|_| ".gbrjob パスの UTF-8 変換に失敗しました。".to_string())?;
        parse_gbrjob_file(Path::new(s))
    }));

    match result {
        Ok(Ok(info)) => {
            if let Some(ref top) = info.copper_top {
                (*out_info).copper_top = copy_str_to_buf(top);
            }
            if let Some(ref bot) = info.copper_bottom {
                (*out_info).copper_bottom = copy_str_to_buf(bot);
            }
            if let Some(ref prof) = info.profile {
                (*out_info).profile = copy_str_to_buf(prof);
            }
            if let Some(th) = info.board_thickness_mm {
                (*out_info).board_thickness_mm = th;
                (*out_info).has_board_thickness = 1;
            }
            1
        }
        Ok(Err(msg)) => {
            write_err(err_buf, err_buf_len, &msg);
            0
        }
        Err(_) => {
            write_err(err_buf, err_buf_len, "Unexpected panic in rk_parse_gbrjob.");
            0
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CString;

    fn cstr_layer(prim: &RkPrimitive) -> String {
        let bytes: Vec<u8> = prim
            .layer
            .iter()
            .take_while(|&&c| c != 0)
            .map(|&c| c as u8)
            .collect();
        String::from_utf8_lossy(&bytes).to_string()
    }

    #[test]
    fn test_edge_cuts_line_and_arcs() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
D10*
X0Y0D02*
X10000000Y0D01*
G75*
G03*
X0Y10000000I-10000000J0D01*
G02*
X-10000000Y0I0J-10000000D01*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);
        let mut out = Vec::new();
        let mut bounds = Bounds::empty();
        convert_edge_cuts(&geom, "Edge_Cuts", &mut out, &mut bounds);

        assert_eq!(out.len(), 3);
        assert_eq!(out[0].kind, RK_PRIM_LINE);
        assert_eq!(cstr_layer(&out[0]), "Edge_Cuts");

        // CCW 円弧: 0 deg -> 90 deg
        assert_eq!(out[1].kind, RK_PRIM_ARC);
        assert!((out[1].start_deg - 0.0).abs() < 1e-3);
        assert!((out[1].end_deg - 90.0).abs() < 1e-3);

        // CW 円弧: 90 deg -> 180 deg なので NCVC 向けに入れ替えられ 180 -> 90 になる
        assert_eq!(out[2].kind, RK_PRIM_ARC);
        assert!((out[2].start_deg - 180.0).abs() < 1e-3);
        assert!((out[2].end_deg - 90.0).abs() < 1e-3);
    }

    #[test]
    fn test_copper_dark_and_clear() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,1.000000*%
%ADD11C,0.400000*%
%LPD*%
D10*
X0Y0D02*
X5000000Y0D01*
%LPC*%
D11*
X2500000Y0D03*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);
        let mut out = Vec::new();
        let mut bounds = Bounds::empty();
        convert_copper(&geom, "B_Cu", &RkOptions::default(), &mut out, &mut bounds);

        assert!(!out.is_empty());
        assert!(out
            .iter()
            .all(|p| p.kind == RK_PRIM_LINE && cstr_layer(p) == "B_Cu"));
    }

    #[test]
    fn test_isolation_multi_pass_and_simplify() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,1.000000*%
D10*
X0Y0D03*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);

        let mut opts_raw = RkOptions::default();
        opts_raw.isolation_enabled = 1;
        opts_raw.tool_diameter = 0.2;
        opts_raw.isolation_passes = 2;
        opts_raw.isolation_overlap = 0.25;
        opts_raw.simplify_tolerance = 0.0;

        let mut out_raw = Vec::new();
        let mut b_raw = Bounds::empty();
        convert_copper(&geom, "B_Cu", &opts_raw, &mut out_raw, &mut b_raw);

        let mut opts_simp = opts_raw;
        opts_simp.simplify_tolerance = 0.01;
        let mut out_simp = Vec::new();
        let mut b_simp = Bounds::empty();
        convert_copper(&geom, "B_Cu", &opts_simp, &mut out_simp, &mut b_simp);

        assert!(!out_raw.is_empty());
        assert!(out_raw
            .iter()
            .all(|p| cstr_layer(p) == "B_Cu_Iso"));
        // 元の円半径 0.5 にオフセット 0.1 + 0.15 = 0.25 が足され、外周が 0.75 以上になる
        assert!(b_raw.max_x >= 0.74);
        // 間引きにより線分数が減少する
        assert!(out_simp.len() < out_raw.len());
    }

    #[test]
    fn test_mirror_and_drill_points() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
D10*
X0Y0D02*
X10000000Y0D01*
X10000000Y5000000D01*
X0Y5000000D01*
X0Y0D01*
M02*
";
        let drl = "\
M48
METRIC,TZ
T1C0.800
%
T1
X2.0Y1.0
M30
";
        let dir = std::env::temp_dir();
        let edge_path = dir.join("readkicad_mirror_Edge_Cuts.gbr");
        let drl_path = dir.join("readkicad_mirror.drl");
        std::fs::write(&edge_path, gbr).unwrap();
        std::fs::write(&drl_path, drl).unwrap();

        let mut opts = RkOptions::default();
        opts.mirror_axis = RK_MIRROR_X_COORD;
        opts.drill_as_points = 1;

        let doc = load_kicad_files(&[edge_path.as_path(), drl_path.as_path()], &opts).unwrap();
        let _ = std::fs::remove_file(&edge_path);
        let _ = std::fs::remove_file(&drl_path);

        let drill_pts: Vec<&RkPrimitive> = doc
            .primitives
            .iter()
            .filter(|p| p.kind == RK_PRIM_POINT)
            .collect();
        assert_eq!(drill_pts.len(), 1);
        // 外形 X 範囲 [0, 10] の中心 x=5 で反転すると x=2 は x=8 になる
        assert!((drill_pts[0].x1 - 8.0).abs() < 1e-4);
        assert!((drill_pts[0].y1 - 1.0).abs() < 1e-4);
    }

    #[test]
    fn test_excellon_holes_and_slots() {
        let drl = "\
M48
METRIC,TZ
T1C0.800
T2C1.200
%
T1
X10.0Y20.0
T2
X30.0Y40.0G85X35.0Y40.0
M30
";
        let tmp = std::env::temp_dir().join("readkicad_test_sample.drl");
        std::fs::write(&tmp, drl).unwrap();
        let doc = load_kicad_file(&tmp).unwrap();
        let _ = std::fs::remove_file(&tmp);

        assert_eq!(doc.primitives.len(), 2);
        assert_eq!(doc.primitives[0].kind, RK_PRIM_CIRCLE);
        assert_eq!(cstr_layer(&doc.primitives[0]), "Drill_D0.80");
        assert!((doc.primitives[0].r - 0.4).abs() < 1e-6);

        assert_eq!(doc.primitives[1].kind, RK_PRIM_LINE);
        assert_eq!(cstr_layer(&doc.primitives[1]), "Slot_D1.20");
        assert!(doc.has_origin);
    }

    #[test]
    fn test_altaircam_samples_batch_and_options() {
        let Some(sample_root) = std::env::var_os("READKICAD_SAMPLE_DIR") else {
            return;
        };
        let sample_dir = Path::new(&sample_root);
        if !sample_dir.exists() {
            return;
        }

        let p_edge = sample_dir.join("SSP4-Edge_Cuts.gbr");
        let p_bcu = sample_dir.join("SSP4-B_Cu.gbr");
        let p_drl = sample_dir.join("SSP4.drl");

        let c_edge = CString::new(p_edge.to_string_lossy().as_bytes()).unwrap();
        let c_bcu = CString::new(p_bcu.to_string_lossy().as_bytes()).unwrap();
        let c_drl = CString::new(p_drl.to_string_lossy().as_bytes()).unwrap();
        let ptrs = [c_edge.as_ptr(), c_bcu.as_ptr(), c_drl.as_ptr()];

        // 1. 間引きなし・アイソレーションあり
        let mut opts_no_simp = rk_default_options();
        opts_no_simp.mirror_axis = RK_MIRROR_X_COORD;
        opts_no_simp.isolation_enabled = 1;
        opts_no_simp.tool_diameter = 0.2;
        opts_no_simp.isolation_passes = 2;
        opts_no_simp.simplify_tolerance = 0.0;

        let mut doc_no_simp = RkDocument {
            primitives: std::ptr::null_mut(),
            count: 0,
            capacity: 0,
            origin_x: 0.0,
            origin_y: 0.0,
            has_origin: 0,
            warnings_utf8: std::ptr::null_mut(),
        };
        let mut err = [0 as c_char; 512];
        let ok1 = unsafe {
            rk_load_files(
                ptrs.as_ptr(),
                ptrs.len(),
                &opts_no_simp,
                &mut doc_no_simp,
                err.as_mut_ptr(),
                err.len(),
            )
        };
        assert_eq!(ok1, 1);
        let count_no_simp = doc_no_simp.count;
        unsafe { rk_free_document(&mut doc_no_simp) };

        // 2. 間引きあり・アイソレーションあり・X反転
        let mut opts_simp = opts_no_simp;
        opts_simp.simplify_tolerance = 0.005;

        let mut doc_simp = RkDocument {
            primitives: std::ptr::null_mut(),
            count: 0,
            capacity: 0,
            origin_x: 0.0,
            origin_y: 0.0,
            has_origin: 0,
            warnings_utf8: std::ptr::null_mut(),
        };
        let ok2 = unsafe {
            rk_load_files(
                ptrs.as_ptr(),
                ptrs.len(),
                &opts_simp,
                &mut doc_simp,
                err.as_mut_ptr(),
                err.len(),
            )
        };
        assert_eq!(ok2, 1);
        assert!(doc_simp.count > 0);
        assert!(doc_simp.count < count_no_simp);
        assert_eq!(doc_simp.has_origin, 1);

        let slice = unsafe { std::slice::from_raw_parts(doc_simp.primitives, doc_simp.count) };
        assert!(slice.iter().any(|p| cstr_layer(p) == "Edge_Cuts"));
        assert!(slice.iter().any(|p| cstr_layer(p) == "B_Cu_Iso"));
        assert!(slice.iter().any(|p| cstr_layer(p).starts_with("Drill_D")));

        unsafe { rk_free_document(&mut doc_simp) };
    }

    #[test]
    fn test_edge_outside_margin_and_gaps() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
D10*
X0Y0D02*
X20000000Y0D01*
X20000000Y10000000D01*
X0Y10000000D01*
X0Y0D01*
M02*
";
        let dir = std::env::temp_dir();
        let edge_path = dir.join("readkicad_test_Edge_Cuts_margin_gaps.gbr");
        std::fs::write(&edge_path, gbr).unwrap();

        // 外側カット (ツール径 1.0mm) + マージン 0.5mm -> 片側 1.0mm 拡張
        let mut opts_out = rk_default_options();
        opts_out.edge_cut_mode = RK_EDGE_OUTSIDE;
        opts_out.edge_tool_diameter = 1.0;
        opts_out.edge_margin = 0.5;
        opts_out.edge_gap_mode = RK_GAP_NONE;

        let doc_out = load_kicad_files(&[edge_path.as_path()], &opts_out).unwrap();
        assert!(
            (doc_out.origin_x - (-1.0)).abs() < 1e-3,
            "origin=({}, {}), count={}",
            doc_out.origin_x,
            doc_out.origin_y,
            doc_out.primitives.len()
        );
        assert!((doc_out.origin_y - (-1.0)).abs() < 1e-3);

        let max_x = doc_out
            .primitives
            .iter()
            .flat_map(|p| [p.x1, p.x2])
            .fold(f64::NEG_INFINITY, f64::max);
        let max_y = doc_out
            .primitives
            .iter()
            .flat_map(|p| [p.y1, p.y2])
            .fold(f64::NEG_INFINITY, f64::max);
        assert!((max_x - 21.0).abs() < 1e-3);
        assert!((max_y - 11.0).abs() < 1e-3);

        // 上下2箇所保持タブ + 四方保持タブ
        let mut opts_tb = opts_out;
        opts_tb.edge_gap_mode = RK_GAP_TOP_BOTTOM;
        opts_tb.edge_gap_size = 2.0;
        let doc_tb = load_kicad_files(&[edge_path.as_path()], &opts_tb).unwrap();
        // 中央 x=10 付近 (x in [8.5, 11.5]) を跨ぐ線分が存在しないことを確認
        assert!(!doc_tb.primitives.iter().any(|p| {
            let min_seg_x = p.x1.min(p.x2);
            let max_seg_x = p.x1.max(p.x2);
            min_seg_x < 9.5 && max_seg_x > 10.5
        }));

        let mut opts_four = opts_out;
        opts_four.edge_gap_mode = RK_GAP_FOUR_SIDES;
        opts_four.edge_gap_size = 2.0;
        let doc_four = load_kicad_files(&[edge_path.as_path()], &opts_four).unwrap();
        assert!(doc_four.primitives.len() >= 4);

        let _ = std::fs::remove_file(&edge_path);
    }

    #[test]
    fn test_altaircam_sample_edge_outside_and_four_gaps() {
        let Some(sample_root) = std::env::var_os("READKICAD_SAMPLE_DIR") else {
            return;
        };
        let sample_edge = Path::new(&sample_root).join("SSP4-Edge_Cuts.gbr");
        if !sample_edge.exists() {
            return;
        }
        let mut opts = rk_default_options();
        opts.edge_cut_mode = RK_EDGE_OUTSIDE;
        opts.edge_tool_diameter = 1.0;
        opts.edge_margin = 0.2;
        opts.edge_gap_mode = RK_GAP_FOUR_SIDES;
        opts.edge_gap_size = 2.0;

        let doc = load_kicad_files(&[sample_edge.as_path()], &opts).unwrap();
        assert!(!doc.primitives.is_empty());
        assert!(doc.primitives.iter().all(|p| cstr_layer(p) == "Edge_Cuts"));
    }

    #[test]
    fn test_export_nci_and_ncl_files() {
        let out_dir = std::env::temp_dir().join("readkicad_nci_export_test");
        let _ = std::fs::remove_dir_all(&out_dir);

        let params = rk_default_cutting_params();
        let layers = vec![
            "B_Cu_Iso".to_string(),
            "Edge_Cuts".to_string(),
            "Drill_D0.80".to_string(),
        ];
        export_nci_and_ncl(&out_dir, "pcb_layers.ncl", &layers, &params).unwrap();

        let copper = std::fs::read_to_string(out_dir.join("pcb_copper.nci")).unwrap();
        let edge = std::fs::read_to_string(out_dir.join("pcb_edge.nci")).unwrap();
        let drill = std::fs::read_to_string(out_dir.join("pcb_drill.nci")).unwrap();
        let ncl = std::fs::read_to_string(out_dir.join("pcb_layers.ncl")).unwrap();

        assert!(copper.contains("Spindle") && copper.contains("-0.060"));
        assert!(edge.contains("Deep                =        1") && edge.contains("DeepFinal"));
        assert!(drill.contains("DrillZ") && drill.contains("DrillCircle         =        1"));
        assert!(ncl.contains("B_Cu_Iso, 1, .\\pcb_copper.nci"));
        assert!(ncl.contains("Edge_Cuts, 1, .\\pcb_edge.nci"));
        assert!(ncl.contains("Drill_D0.80, 1, .\\pcb_drill.nci"));

        let _ = std::fs::remove_dir_all(&out_dir);
    }

    #[test]
    fn test_gerber_dark_clear_dark_order() {
        // Dark -> Clear -> Dark の順で描画したとき、最後の Dark が残ることを検証
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,4.000000*%
%ADD11C,2.000000*%
%ADD12C,1.000000*%
%LPD*%
D10*
X0Y0D03*
%LPC*%
D11*
X0Y0D03*
%LPD*%
D12*
X0Y0D03*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);
        let contours = generate_copper_contours(&geom, 0.05, 0.0);
        // 外側リング + 内側円 (半径0.5) が生成されるため 3 輪郭以上存在する
        assert!(contours.len() >= 3, "contours={}", contours.len());
        let has_center_island = contours.iter().any(|loop_pts| {
            let max_x = loop_pts.iter().map(|p| p.x).fold(f64::NEG_INFINITY, f64::max);
            let min_x = loop_pts.iter().map(|p| p.x).fold(f64::INFINITY, f64::min);
            (max_x - 0.5).abs() < 0.05 && (min_x - (-0.5)).abs() < 0.05
        });
        assert!(has_center_island);
    }

    #[test]
    fn test_gerber_aperture_hole_and_macro_negative() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%AMTESTMAC*
21,1,2.0+$1,1.0,0,0,0*
%
%ADD10C,2.000000X0.800000*%
%ADD11TESTMAC,-0.5*%
D10*
X0Y0D03*
D11*
X10000000Y0D03*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);
        let contours = generate_copper_contours(&geom, 0.05, 0.0);
        // D10 ドーナツ (外円 + 内穴) と D11 矩形 (幅1.5) の計 3 輪郭
        assert_eq!(contours.len(), 3);
        let has_macro_rect = contours.iter().any(|loop_pts| {
            let min_x = loop_pts.iter().map(|p| p.x).fold(f64::INFINITY, f64::min);
            let max_x = loop_pts.iter().map(|p| p.x).fold(f64::NEG_INFINITY, f64::max);
            (min_x - 9.25).abs() < 0.05 && (max_x - 10.75).abs() < 0.05
        });
        assert!(has_macro_rect);
    }

    #[test]
    fn test_gerber_g40_not_comment_and_combined_g_codes() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.100000*%
G40*
D10*
X10000000Y0D02*
G01G74G03X0Y10000000I10000000J0D01*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr);
        assert_eq!(geom.arcs.len(), 1);
        let arc = &geom.arcs[0];
        assert!(!arc.clockwise);
        // (10, 0) -> (0, 10) への CCW 90度円弧の中心は (0, 0)
        assert!((arc.center.x - 0.0).abs() < 1e-4, "cx={}", arc.center.x);
        assert!((arc.center.y - 0.0).abs() < 1e-4, "cy={}", arc.center.y);
    }

    #[test]
    fn test_excellon_inch_tz_lz_incremental_and_routing_slot() {
        // 1. INCH (既定 2:4) + TZ 整数座標 + G91 インクリメンタル + ルーティングスロット
        let drl_tz = "\
M48
INCH,TZ
T1C0.040
%
T1
X010000Y005000
G91
X005000Y005000
G90
G00X020000Y010000
M15
G01X025000Y010000
M16
G05
M30
";
        let mut parser = ExcellonParser::new();
        let data = parser.parse(drl_tz);
        assert_eq!(data.holes.len(), 2);
        // 1 inch = 25.4mm, 0.5 inch = 12.7mm
        assert!((data.holes[0].position.x - 25.4).abs() < 1e-3);
        assert!((data.holes[0].position.y - 12.7).abs() < 1e-3);
        assert!((data.holes[1].position.x - 38.1).abs() < 1e-3);
        assert!((data.holes[1].position.y - 25.4).abs() < 1e-3);
        assert_eq!(data.slots.len(), 1);
        assert!((data.slots[0].start.x - 50.8).abs() < 1e-3);
        assert!((data.slots[0].end.x - 63.5).abs() < 1e-3);

        // 2. M71 (METRIC 3:3) + LZ 整数座標: X012 は 012.000mm
        let drl_lz = "\
M48
M71
METRIC,LZ
T1C0.800
%
T1
X012Y005
M30
";
        let mut parser_lz = ExcellonParser::new();
        let data_lz = parser_lz.parse(drl_lz);
        assert_eq!(data_lz.holes.len(), 1);
        assert!((data_lz.holes[0].position.x - 12.0).abs() < 1e-3);
        assert!((data_lz.holes[0].position.y - 5.0).abs() < 1e-3);
    }

    #[test]
    fn test_edge_circle_cutout_and_l_shape_gaps() {
        // 1. 外周矩形 [0, 30]x[0, 20] + 内部円くり抜き (cx=15, cy=10, r=3) + 外側カット (1mm径 -> 片側0.5mm)
        let gbr_cutout = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
%ADD11C,6.000000*%
D10*
X0Y0D02*
X30000000Y0D01*
X30000000Y20000000D01*
X0Y20000000D01*
X0Y0D01*
D11*
X15000000Y10000000D03*
M02*
";
        let mut parser = GerberParser::new();
        let geom = parser.parse(gbr_cutout);
        let paths = generate_edge_cuts_paths(
            &geom,
            EdgeCutMode::Outside,
            1.0,
            0.0,
            EdgeGapMode::TopBottom,
            2.0,
            0.05,
            0.0,
        );
        // 外周の上下にタブが入り、さらに内部穴が閉ループで残る
        assert!(paths.len() >= 2, "paths={}", paths.len());
        let has_inner_hole = paths.iter().any(|pts| {
            let min_x = pts.iter().map(|p| p.x).fold(f64::INFINITY, f64::min);
            let max_x = pts.iter().map(|p| p.x).fold(f64::NEG_INFINITY, f64::max);
            // 半径3の穴が内側へ0.5オフセット -> 半径2.5 -> X範囲 [12.5, 17.5]
            min_x > 11.5 && max_x < 18.5
        });
        assert!(has_inner_hole);

        // 2. L字型基板で TopBottom タブを有効にしても、中央の内側水平辺 (y=10) が切れないこと
        let gbr_l = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
D10*
X0Y0D02*
X20000000Y0D01*
X20000000Y10000000D01*
X10000000Y10000000D01*
X10000000Y20000000D01*
X0Y20000000D01*
X0Y0D01*
M02*
";
        let mut parser_l = GerberParser::new();
        let geom_l = parser_l.parse(gbr_l);
        let paths_l = generate_edge_cuts_paths(
            &geom_l,
            EdgeCutMode::Outside,
            1.0,
            0.0,
            EdgeGapMode::TopBottom,
            2.0,
            0.05,
            0.0,
        );
        // 外周は底辺 y=-0.5 の1箇所だけ分割（上辺 y=20.5 は x=10 付近にないため）され、
        // L字内側の水平段差 (y=9.5..10.5, x=10..15) は分割されず繋がっている
        let has_intact_inner_step = paths_l.iter().any(|pts| {
            pts.windows(2).any(|w| {
                let y_mid = (w[0].y + w[1].y) * 0.5;
                let x_lo = w[0].x.min(w[1].x);
                let x_hi = w[0].x.max(w[1].x);
                (y_mid - 10.5).abs() < 0.2 && x_lo < 10.6 && x_hi > 19.0
            })
        });
        assert!(has_intact_inner_step);
    }

    #[test]
    fn test_explicit_input_kind_override() {
        let gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.050000*%
D10*
X0Y0D02*
X10000000Y0D01*
X10000000Y10000000D01*
X0Y10000000D01*
X0Y0D01*
M02*
";
        let dir = std::env::temp_dir();
        let ambiguous_edge = dir.join("myboard.gbr");
        let ambiguous_cu = dir.join("profile_cu.gbr");
        std::fs::write(&ambiguous_edge, gbr).unwrap();
        std::fs::write(&ambiguous_cu, gbr).unwrap();

        let specs = [
            InputFileSpec {
                path: ambiguous_edge.as_path(),
                kind: RK_FILE_EDGE,
            },
            InputFileSpec {
                path: ambiguous_cu.as_path(),
                kind: RK_FILE_COPPER,
            },
        ];
        let doc = load_kicad_inputs(&specs, &RkOptions::default()).unwrap();
        let _ = std::fs::remove_file(&ambiguous_edge);
        let _ = std::fs::remove_file(&ambiguous_cu);

        assert!(doc.primitives.iter().any(|p| cstr_layer(p) == "Edge_Cuts"));
        assert!(doc.primitives.iter().any(|p| cstr_layer(p) == "Copper"));
    }

    #[test]
    fn test_ncl_layer_order_and_prefix_export() {
        let out_dir = std::env::temp_dir().join("readkicad_nci_prefix_test");
        let _ = std::fs::remove_dir_all(&out_dir);

        let params = rk_default_cutting_params();
        let layers = vec![
            "Edge_Cuts".to_string(),
            "Drill_D1.20".to_string(),
            "Slot_D1.00".to_string(),
            "Drill_D0.40".to_string(),
            "B_Cu_Iso".to_string(),
            "Edge_Cuts".to_string(),
        ];
        export_nci_and_ncl_with_prefix(&out_dir, "", &layers, &params, "MyBoard").unwrap();

        assert!(out_dir.join("MyBoard_copper.nci").exists());
        assert!(out_dir.join("MyBoard_edge.nci").exists());
        assert!(out_dir.join("MyBoard_drill.nci").exists());
        let ncl = std::fs::read_to_string(out_dir.join("MyBoard_layers.ncl")).unwrap();
        let lines: Vec<&str> = ncl
            .lines()
            .filter(|l| !l.starts_with('#') && !l.trim().is_empty())
            .collect();
        assert_eq!(lines.len(), 5);
        assert!(lines[0].starts_with("B_Cu_Iso, 1, .\\MyBoard_copper.nci"));
        assert!(lines[1].starts_with("Drill_D0.40, 1, .\\MyBoard_drill.nci"));
        assert!(lines[2].starts_with("Drill_D1.20, 1, .\\MyBoard_drill.nci"));
        assert!(lines[3].starts_with("Slot_D1.00, 1, .\\MyBoard_edge.nci"));
        assert!(lines[4].starts_with("Edge_Cuts, 1, .\\MyBoard_edge.nci"));

        let _ = std::fs::remove_dir_all(&out_dir);
    }

    #[test]
    fn test_presets_match_default_render() {
        let presets_dir = Path::new(env!("CARGO_MANIFEST_DIR"))
            .parent()
            .unwrap()
            .join("presets");
        let params = rk_default_cutting_params();
        let cu_preset = std::fs::read_to_string(presets_dir.join("pcb_copper.nci")).unwrap();
        let ed_preset = std::fs::read_to_string(presets_dir.join("pcb_edge.nci")).unwrap();
        let dr_preset = std::fs::read_to_string(presets_dir.join("pcb_drill.nci")).unwrap();

        let norm = |s: &str| -> Vec<String> {
            s.replace("\r\n", "\n")
                .lines()
                .map(|l| l.split_whitespace().collect::<Vec<_>>().join(" "))
                .filter(|l| !l.is_empty())
                .collect()
        };

        assert_eq!(norm(&cu_preset), norm(&render_copper_nci(&params)));
        assert_eq!(norm(&ed_preset), norm(&render_edge_nci(&params)));
        assert_eq!(norm(&dr_preset), norm(&render_drill_nci(&params)));
    }

    #[test]
    fn test_write_err_utf8_boundary_safe() {
        let mut buf = [0 as c_char; 8];
        let msg = "日本語エラーメッセージ";
        unsafe { write_err(buf.as_mut_ptr(), buf.len(), msg) };
        let cstr = unsafe { CStr::from_ptr(buf.as_ptr()) };
        let s = cstr.to_str().expect("valid UTF-8");
        assert!(!s.is_empty());
        assert!(s.len() <= 7);
    }

    #[test]
    fn test_gerber_invalid_coord_and_macro_returns_error() {
        let bad_coord_gbr = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10C,0.200000*%
D10*
X10abcY0D01*
M02*
";
        let mut p1 = GerberParser::new();
        let err1 = p1.parse_checked(bad_coord_gbr).unwrap_err();
        assert!(err1.contains("5 行目"), "err={}", err1);

        let bad_macro_syntax = "\
%FSLAX46Y46*%
%MOMM*%
%AMBAD*
21,1,1+abc,1,0,0,0*
%
%ADD10BAD*%
D10*
X0Y0D03*
M02*
";
        let mut p2 = GerberParser::new();
        assert!(p2.parse_checked(bad_macro_syntax).is_err());

        let bad_macro_div0 = "\
%FSLAX46Y46*%
%MOMM*%
%AMDIV0*
21,1,1/0,1,0,0,0*
%
%ADD10DIV0*%
D10*
X0Y0D03*
M02*
";
        let mut p3 = GerberParser::new();
        assert!(p3.parse_checked(bad_macro_div0).is_err());
    }

    #[test]
    fn test_gerber_rect_aperture_d01_sweep() {
        // 1. 水平引き (2.0 x 1.0 の矩形を (0,0)->(5,0) へ掃引 -> [-1, 6] x [-0.5, 0.5] の4頂点ポリゴン)
        let gbr_h = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10R,2.0X1.0*%
D10*
X0Y0D02*
X5000000Y0D01*
M02*
";
        let mut p_h = GerberParser::new();
        let geom_h = p_h.parse_checked(gbr_h).unwrap();
        assert_eq!(geom_h.polygons.len(), 1);
        assert_eq!(geom_h.segments.len(), 0);
        let pts_h = &geom_h.polygons[0].points;
        assert_eq!(pts_h.len(), 4);
        let min_x = pts_h.iter().map(|p| p.x).fold(f64::INFINITY, f64::min);
        let max_x = pts_h.iter().map(|p| p.x).fold(f64::NEG_INFINITY, f64::max);
        let min_y = pts_h.iter().map(|p| p.y).fold(f64::INFINITY, f64::min);
        let max_y = pts_h.iter().map(|p| p.y).fold(f64::NEG_INFINITY, f64::max);
        assert!((min_x - (-1.0)).abs() < 1e-6);
        assert!((max_x - 6.0).abs() < 1e-6);
        assert!((min_y - (-0.5)).abs() < 1e-6);
        assert!((max_y - 0.5).abs() < 1e-6);

        // 2. 斜め引き (0,0)->(4,3) の矩形掃引は 6 角形の凸包になる
        let gbr_d = "\
%FSLAX46Y46*%
%MOMM*%
%ADD10R,2.0X1.0*%
D10*
X0Y0D02*
X4000000Y3000000D01*
M02*
";
        let mut p_d = GerberParser::new();
        let geom_d = p_d.parse_checked(gbr_d).unwrap();
        assert_eq!(geom_d.polygons.len(), 1);
        assert_eq!(geom_d.polygons[0].points.len(), 6);
    }

    #[test]
    fn test_excellon_invalid_coord_routing_transition_and_g85_errors() {
        // 1. 不正座標は行番号付きエラーになる
        let bad_coord = "\
M48
METRIC,TZ
T1C0.800
%
T1
X12.3.4Y5.0
M30
";
        assert!(ExcellonParser::new().parse_checked(bad_coord).is_err());

        // 2. G00->M15->G01->M16 後に G05 なしで生座標が来たらエラー
        let bad_route_exit = "\
M48
METRIC,TZ
T1C0.800
%
T1
G00X0.0Y0.0
M15
G01X10.0Y0.0
M16
X30.0Y30.0
M30
";
        assert!(ExcellonParser::new().parse_checked(bad_route_exit).is_err());

        // 3. M16 後にツール切替 T2 を挟めば丸穴として読め、M16 後に G00 で次スロットへ移るのも正常
        let valid_transitions = "\
M48
METRIC,TZ
T1C1.000
T2C0.800
%
T1
G00X0.0Y0.0
M15
G01X10.0Y0.0
M16
G00X20.0Y0.0
M15
G01X25.0Y0.0
M16
T2
X30.0Y30.0
M30
";
        let ok_data = ExcellonParser::new().parse_checked(valid_transitions).unwrap();
        assert_eq!(ok_data.slots.len(), 2);
        assert_eq!(ok_data.holes.len(), 1);
        assert!((ok_data.holes[0].position.x - 30.0).abs() < 1e-4);

        // 4. G85 終点欠落と未初期化開始点欠落はエラー、片軸モーダル省略は正常
        let missing_end = "M48\nMETRIC,TZ\nT1C1.0\n%\nT1\nX10.0Y10.0G85\nM30\n";
        assert!(ExcellonParser::new().parse_checked(missing_end).is_err());

        let uninit_start = "M48\nMETRIC,TZ\nT1C1.0\n%\nT1\nG85X10.0Y10.0\nM30\n";
        assert!(ExcellonParser::new().parse_checked(uninit_start).is_err());

        let modal_slot = "M48\nMETRIC,TZ\nT1C1.0\n%\nT1\nX10.0Y20.0G85X15.0\nM30\n";
        let slot_data = ExcellonParser::new().parse_checked(modal_slot).unwrap();
        assert_eq!(slot_data.slots.len(), 1);
        assert!((slot_data.slots[0].start.x - 10.0).abs() < 1e-4);
        assert!((slot_data.slots[0].start.y - 20.0).abs() < 1e-4);
        assert!((slot_data.slots[0].end.x - 15.0).abs() < 1e-4);
        assert!((slot_data.slots[0].end.y - 20.0).abs() < 1e-4);
    }

    #[test]
    fn test_x2_file_function_parse_rules() {
        assert_eq!(parse_x2_file_function("%TF.FileFunction,Copper,L1,Top*%"), X2Function::CopperTop);
        assert_eq!(parse_x2_file_function("%TF.FileFunction,Copper,L2,Bot*%"), X2Function::CopperBottom);
        assert_eq!(parse_x2_file_function("%TF.FileFunction,Profile,NP*%"), X2Function::Profile);
        assert_eq!(parse_x2_file_function("%TF.FileFunction,Copper,L2,Inr*%"), X2Function::Unknown);
        assert_eq!(parse_x2_file_function("%TF.FileFunction,Soldermask,Top*%"), X2Function::Unknown);
        assert_eq!(parse_x2_file_function("%FSLAX46Y46*%"), X2Function::Unknown);
    }

    #[test]
    fn test_x2_file_function_used_when_filename_is_ambiguous() {
        let dir = std::env::temp_dir().join("readkicad_issue4_x2_test");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let body = "%FSLAX46Y46*%\n%MOMM*%\n%ADD10C,0.5*%\nD10*\nX0Y0D02*\nX10000000Y0D01*\nM02*\n";
        let bot = dir.join("a.gbr");
        let edge = dir.join("b.gbr");
        let plain = dir.join("c.gbr");
        std::fs::write(&bot, format!("%TF.FileFunction,Copper,L2,Bot*%\n{}", body)).unwrap();
        std::fs::write(&edge, format!("%TF.FileFunction,Profile,NP*%\n{}", body)).unwrap();
        std::fs::write(&plain, body).unwrap();
        let opts = RkOptions::default();

        let layers = |p: &Path| -> Vec<String> {
            let doc = load_kicad_files(&[p], &opts).unwrap();
            let mut v: Vec<String> = doc
                .primitives
                .iter()
                .map(|pr| {
                    let end = pr.layer.iter().position(|&c| c == 0).unwrap_or(64);
                    let bytes: Vec<u8> = pr.layer[..end].iter().map(|&c| c as u8).collect();
                    String::from_utf8(bytes).unwrap()
                })
                .collect();
            v.dedup();
            v
        };
        assert_eq!(layers(&bot), vec!["B_Cu"]);
        assert_eq!(layers(&edge), vec!["Edge_Cuts"]);
        // 属性なしは従来どおり Copper へフォールバックする
        assert_eq!(layers(&plain), vec!["Copper"]);

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn test_gerber_noncircular_aperture_line_and_arc_sweep() {
        let gerber = r#"
%FSLAX46Y46*%
%MOMM*%
%AMBAR*21,1,2.0,0.5,0,0,0*%
%ADD10O,2.0X1.0*%
%ADD11P,2.0X6X0*%
%ADD12BAR*%
%ADD13R,2.0X1.0*%
D10*
X0Y0D02*
X10000000Y0D01*
D11*
X0Y5000000D02*
X10000000Y5000000D01*
D12*
X0Y10000000D02*
X10000000Y10000000D01*
D13*
G75*
G03*
X10000000Y0D02*
X0Y10000000I-10000000J0D01*
M02*
"#;
        let geom = GerberParser::new().parse_checked(gerber).unwrap();
        // 長円・多角形・マクロの線描画と矩形の円弧描画がすべてポリゴン掃引として生成される
        assert!(geom.segments.is_empty());
        assert!(geom.arcs.is_empty());
        assert!(geom.polygons.len() >= 7);
    }

    #[test]
    fn test_parse_gbrjob_extracts_files_and_thickness() {
        let json = r#"{
  "Header": { "GenerationSoftware": { "Vendor": "KiCad" } },
  "GeneralSpecs": { "BoardThickness": 1.6, "LayerNumber": 2 },
  "FilesAttributes": [
    { "Path": "board-F_Cu.gtl", "FileFunction": "Copper,L1,Top", "FilePolarity": "Positive" },
    { "Path": "board-B_Cu.gbl", "FileFunction": "Copper,L2,Bot", "FilePolarity": "Positive" },
    { "Path": "board-Edge_Cuts.gm1", "FileFunction": "Profile", "FilePolarity": "Positive" }
  ]
}"#;
        let info = crate::core::gbrjob::parse_gbrjob_str(json).unwrap();
        assert_eq!(info.copper_top.as_deref(), Some("board-F_Cu.gtl"));
        assert_eq!(info.copper_bottom.as_deref(), Some("board-B_Cu.gbl"));
        assert_eq!(info.profile.as_deref(), Some("board-Edge_Cuts.gm1"));
        assert_eq!(info.board_thickness_mm, Some(1.6));

        assert!(crate::core::gbrjob::parse_gbrjob_str("not json").is_err());
    }

    #[test]
    fn test_mill_large_holes_routed_to_end_mill() {
        let dir = std::env::temp_dir().join("readkicad_issue10_mill_test");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let drl = dir.join("holes.drl");
        std::fs::write(
            &drl,
            "M48\nMETRIC,TZ\nT1C0.800\nT2C3.200\n%\nT1\nX5.0Y5.0\nT2\nX20.0Y5.0\nM30\n",
        )
        .unwrap();

        let layer_of = |pr: &RkPrimitive| -> String {
            let end = pr.layer.iter().position(|&c| c == 0).unwrap_or(64);
            let bytes: Vec<u8> = pr.layer[..end].iter().map(|&c| c as u8).collect();
            String::from_utf8(bytes).unwrap()
        };

        // 無効時 (既定) は全てドリル扱い
        let doc = load_kicad_files(&[drl.as_path()], &RkOptions::default()).unwrap();
        assert!(doc.primitives.iter().all(|p| layer_of(p).starts_with("Drill_")));

        // しきい値 1.5mm、外形ツール径 1.0mm: 3.2mm 穴は半径 1.1mm の円になる
        let mut opts = RkOptions::default();
        opts.mill_hole_min_diameter = 1.5;
        opts.edge_tool_diameter = 1.0;
        let doc = load_kicad_files(&[drl.as_path()], &opts).unwrap();
        let mill: Vec<_> = doc.primitives.iter().filter(|p| layer_of(p) == "Mill_Hole").collect();
        assert_eq!(mill.len(), 1);
        assert!((mill[0].r - 1.1).abs() < 1e-6);
        assert!((mill[0].x1 - 20.0).abs() < 1e-6);
        assert_eq!(
            doc.primitives.iter().filter(|p| layer_of(p) == "Drill_D0.80").count(),
            1
        );

        // ツールが穴より大きい場合はドリル扱いに戻す
        opts.edge_tool_diameter = 4.0;
        let doc = load_kicad_files(&[drl.as_path()], &opts).unwrap();
        assert!(doc.primitives.iter().all(|p| layer_of(p) != "Mill_Hole"));

        // .ncl は外形用 nci を使い、外形より前 (ドリル・長穴の後) に並ぶ
        let layers = sort_and_dedup_layers(&[
            "Edge_Cuts".to_string(),
            "Mill_Hole".to_string(),
            "Slot_D1.00".to_string(),
            "Drill_D0.80".to_string(),
        ]);
        assert_eq!(layers, vec!["Drill_D0.80", "Slot_D1.00", "Mill_Hole", "Edge_Cuts"]);
        let ncl = render_layers_ncl(&layers, &RkCuttingParams::default());
        let line = ncl.lines().find(|l| l.starts_with("Mill_Hole")).unwrap();
        assert!(line.contains("_edge.nci"));

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn test_gerber_supported_commands_emit_no_warnings() {
        let gerber = r#"
%TF.GenerationSoftware,KiCad,Pcbnew,8.0*%
%FSLAX46Y46*%
%MOMM*%
%TA.AperFunction,Conductor*%
%AMROUNDRECT*1,1,0.5,0,0,0*%
%ADD10C,0.5*%
%LPD*%
%LMN*%
%LR0.0*%
%LS1.0*%
%SR*%
%AB*%
D10*
X0Y0D02*
X10000000Y0D01*
%TD*%
M02*
"#;
        let (geom, warnings) = GerberParser::new().parse_checked_with_warnings(gerber).unwrap();
        assert!(warnings.is_empty(), "期待しない警告: {:?}", warnings);
        assert_eq!(geom.segments.len(), 1);
    }

    #[test]
    fn test_gerber_unsupported_commands_emit_warnings() {
        let gerber = r#"
%FSLAX46Y46*%
%MOMM*%
%SRX2Y2I5.0J5.0*%
%AB12*%
%LMX*%
%LR90*%
%LS2.0*%
%ZZFOO*%
%ADD10C,0.5*%
D10*
X0Y0D02*
X10000000Y0D01*
M02*
"#;
        let (_geom, warnings) = GerberParser::new().parse_checked_with_warnings(gerber).unwrap();
        let joined = warnings.join("\n");
        for cmd in ["SR", "AB", "LM", "LR", "LS", "ZZ"] {
            assert!(
                joined.contains(cmd),
                "警告に命令 {} が含まれていません: {}",
                cmd,
                joined
            );
        }
    }

    #[test]
    fn test_load_kicad_inputs_and_ffi_warnings() {
        let dir = std::env::temp_dir().join("readkicad_issue6_warn_test");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let gbr_path = dir.join("sample_warn-F_Cu.gbr");
        std::fs::write(
            &gbr_path,
            "%FSLAX46Y46*%\n%MOMM*%\n%SRX2Y1I5.0J0*%\n%ADD10C,0.5*%\nD10*\nX0Y0D02*\nX10000000Y0D01*\nM02*\n",
        )
        .unwrap();

        let opts = RkOptions::default();
        let doc = load_kicad_files(&[gbr_path.as_path()], &opts).unwrap();
        assert_eq!(doc.warnings.len(), 1);
        assert!(doc.warnings[0].contains("sample_warn-F_Cu.gbr"));
        assert!(doc.warnings[0].contains("SR"));

        let c_path = CString::new(gbr_path.to_str().unwrap()).unwrap();
        let input = RkInputFile {
            path_utf8: c_path.as_ptr(),
            kind: RK_FILE_COPPER,
        };
        let mut rk_doc = RkDocument {
            primitives: std::ptr::null_mut(),
            count: 0,
            capacity: 0,
            origin_x: 0.0,
            origin_y: 0.0,
            has_origin: 0,
            warnings_utf8: std::ptr::null_mut(),
        };
        let mut err_buf = [0 as c_char; 256];
        let ok = unsafe {
            rk_load_inputs(
                &input,
                1,
                &opts,
                &mut rk_doc,
                err_buf.as_mut_ptr(),
                err_buf.len(),
            )
        };
        assert_eq!(ok, 1);
        assert!(!rk_doc.warnings_utf8.is_null());
        let warn_str = unsafe { CStr::from_ptr(rk_doc.warnings_utf8) }.to_str().unwrap();
        assert!(warn_str.contains("sample_warn-F_Cu.gbr"));
        assert!(warn_str.contains("SR"));
        unsafe { rk_free_document(&mut rk_doc) };
        assert!(rk_doc.warnings_utf8.is_null());

        let _ = std::fs::remove_dir_all(&dir);
    }
}
