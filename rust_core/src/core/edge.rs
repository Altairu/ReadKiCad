//! AltairCAM (src/core/toolpath.rs) より抽出した基板外形カット・マージン・保持タブ生成ロジック

use std::f64::consts::PI;

use i_overlay::core::fill_rule::FillRule;
use i_overlay::core::overlay_rule::OverlayRule;
use i_overlay::float::single::SingleFloatOverlay;
use i_overlay::mesh::float::outline::offset::OutlineOffset;
use i_overlay::mesh::float::style::{LineJoin, OutlineStyle};

use crate::core::copper::{ensure_ccw, simplify_closed_path, simplify_open_path, ShapesF64};
use crate::core::geometry::{Bounds, Geometry, Point2};
use crate::core::gerber::GerberParser;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EdgeCutMode {
    Raw,
    OnPath,
    Outside,
    Inside,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EdgeGapMode {
    None,
    TopBottom,
    LeftRight,
    FourSides,
}

/// ばらばらの線分・円弧を端点距離で繋ぎ合わせて連続パスにする
fn chain_edge_geometry(geometry: &Geometry, arc_resolution: f64, tol: f64) -> Vec<Vec<Point2>> {
    let mut raw_segments: Vec<Vec<Point2>> = Vec::new();

    for seg in &geometry.segments {
        if seg.start.distance_to(&seg.end) > 1e-5 {
            raw_segments.push(vec![seg.start, seg.end]);
        }
    }
    for arc in &geometry.arcs {
        let pts = GerberParser::sample_arc_points(
            arc.start,
            arc.end,
            arc.center,
            arc.clockwise,
            arc_resolution,
        );
        if pts.len() >= 2 {
            raw_segments.push(pts);
        }
    }

    let mut chains: Vec<Vec<Point2>> = Vec::new();
    while let Some(mut current) = raw_segments.pop() {
        loop {
            let mut merged = false;
            let cur_start = *current.first().unwrap();
            let cur_end = *current.last().unwrap();

            if current.len() >= 3 && cur_start.distance_to(&cur_end) <= tol {
                break;
            }

            for i in 0..raw_segments.len() {
                let cand_start = *raw_segments[i].first().unwrap();
                let cand_end = *raw_segments[i].last().unwrap();

                if cur_end.distance_to(&cand_start) <= tol {
                    let seg = raw_segments.remove(i);
                    current.extend(seg.into_iter().skip(1));
                    merged = true;
                    break;
                } else if cur_end.distance_to(&cand_end) <= tol {
                    let mut seg = raw_segments.remove(i);
                    seg.reverse();
                    current.extend(seg.into_iter().skip(1));
                    merged = true;
                    break;
                } else if cur_start.distance_to(&cand_end) <= tol {
                    let mut seg = raw_segments.remove(i);
                    seg.extend(current.into_iter().skip(1));
                    current = seg;
                    merged = true;
                    break;
                } else if cur_start.distance_to(&cand_start) <= tol {
                    let mut seg = raw_segments.remove(i);
                    seg.reverse();
                    seg.extend(current.into_iter().skip(1));
                    current = seg;
                    merged = true;
                    break;
                }
            }
            if !merged {
                break;
            }
        }
        chains.push(current);
    }

    chains
}

/// 1次元線分 a + t*(b - a) が [band_min, band_max] に入る t in [0, 1] の区間を求める
fn axis_band_interval(a: f64, b: f64, band_min: f64, band_max: f64) -> Option<(f64, f64)> {
    let d = b - a;
    if d.abs() < 1e-12 {
        if a >= band_min && a <= band_max {
            return Some((0.0, 1.0));
        }
        return None;
    }
    let t1 = (band_min - a) / d;
    let t2 = (band_max - a) / d;
    let t_lo = t1.min(t2).max(0.0);
    let t_hi = t1.max(t2).min(1.0);
    if t_hi > t_lo + 1e-9 {
        Some((t_lo, t_hi))
    } else {
        None
    }
}

/// 線分上のパラメータ t in [0, 1] からギャップ帯外の有効区間列を返す
fn clip_segment_outside_gaps(
    a: Point2,
    b: Point2,
    cx: f64,
    cy: f64,
    half: f64,
    mode: EdgeGapMode,
) -> Vec<(f64, f64)> {
    let mut forbidden: Vec<(f64, f64)> = Vec::new();
    if matches!(mode, EdgeGapMode::TopBottom | EdgeGapMode::FourSides) {
        if let Some(iv) = axis_band_interval(a.x, b.x, cx - half, cx + half) {
            forbidden.push(iv);
        }
    }
    if matches!(mode, EdgeGapMode::LeftRight | EdgeGapMode::FourSides) {
        if let Some(iv) = axis_band_interval(a.y, b.y, cy - half, cy + half) {
            forbidden.push(iv);
        }
    }
    if forbidden.is_empty() {
        return vec![(0.0, 1.0)];
    }
    forbidden.sort_by(|u, v| u.0.partial_cmp(&v.0).unwrap_or(std::cmp::Ordering::Equal));

    let mut merged: Vec<(f64, f64)> = Vec::new();
    for (s, e) in forbidden {
        if let Some(last) = merged.last_mut() {
            if s <= last.1 + 1e-9 {
                last.1 = last.1.max(e);
                continue;
            }
        }
        merged.push((s, e));
    }

    let mut kept = Vec::new();
    let mut cursor = 0.0_f64;
    for (s, e) in merged {
        if s > cursor + 1e-6 {
            kept.push((cursor, s));
        }
        cursor = cursor.max(e);
    }
    if cursor < 1.0 - 1e-6 {
        kept.push((cursor, 1.0));
    }
    kept
}

/// 保持タブ（Gaps）の位置にあるパス区間を除外して複数パスに分割する
fn apply_edge_gaps(
    paths: Vec<Vec<Point2>>,
    gap_mode: EdgeGapMode,
    cut_gap_width: f64,
) -> Vec<Vec<Point2>> {
    if paths.is_empty() || gap_mode == EdgeGapMode::None || cut_gap_width <= 0.0 {
        return paths;
    }

    let mut bounds = Bounds::empty();
    for p in &paths {
        for &pt in p {
            bounds.expand_point(pt);
        }
    }
    if !bounds.is_valid() {
        return paths;
    }

    let cx = (bounds.min_x + bounds.max_x) * 0.5;
    let cy = (bounds.min_y + bounds.max_y) * 0.5;
    let half = cut_gap_width * 0.5;

    // 異形基板（L字型など）で内側の辺まで切れないよう、各方向で最外辺の位置を特定する
    let mut top_y = f64::NEG_INFINITY;
    let mut bot_y = f64::INFINITY;
    let mut right_x = f64::NEG_INFINITY;
    let mut left_x = f64::INFINITY;

    for path in &paths {
        for seg in path.windows(2) {
            let a = seg[0];
            let b = seg[1];
            let mid_x = (a.x + b.x) * 0.5;
            let mid_y = (a.y + b.y) * 0.5;
            if matches!(gap_mode, EdgeGapMode::TopBottom | EdgeGapMode::FourSides)
                && axis_band_interval(a.x, b.x, cx - half, cx + half).is_some()
            {
                if mid_y >= cy {
                    top_y = top_y.max(mid_y);
                } else {
                    bot_y = bot_y.min(mid_y);
                }
            }
            if matches!(gap_mode, EdgeGapMode::LeftRight | EdgeGapMode::FourSides)
                && axis_band_interval(a.y, b.y, cy - half, cy + half).is_some()
            {
                if mid_x >= cx {
                    right_x = right_x.max(mid_x);
                } else {
                    left_x = left_x.min(mid_x);
                }
            }
        }
    }

    let mut out_paths: Vec<Vec<Point2>> = Vec::new();

    for path in paths {
        if path.len() < 2 {
            continue;
        }
        let was_closed = path.len() >= 3 && path.first().unwrap().distance_to(path.last().unwrap()) < 1e-4;
        let mut pieces: Vec<Vec<Point2>> = Vec::new();
        let mut current: Vec<Point2> = Vec::new();

        for seg in path.windows(2) {
            let a = seg[0];
            let b = seg[1];
            let mid_x = (a.x + b.x) * 0.5;
            let mid_y = (a.y + b.y) * 0.5;

            let allow_tb = matches!(gap_mode, EdgeGapMode::TopBottom | EdgeGapMode::FourSides)
                && ((mid_y >= cy && top_y.is_finite() && mid_y >= top_y - 0.5)
                    || (mid_y < cy && bot_y.is_finite() && mid_y <= bot_y + 0.5));
            let allow_lr = matches!(gap_mode, EdgeGapMode::LeftRight | EdgeGapMode::FourSides)
                && ((mid_x >= cx && right_x.is_finite() && mid_x >= right_x - 0.5)
                    || (mid_x < cx && left_x.is_finite() && mid_x <= left_x + 0.5));

            let effective_mode = match (allow_tb, allow_lr) {
                (true, true) => EdgeGapMode::FourSides,
                (true, false) => EdgeGapMode::TopBottom,
                (false, true) => EdgeGapMode::LeftRight,
                (false, false) => EdgeGapMode::None,
            };

            let kept_intervals = if effective_mode == EdgeGapMode::None {
                vec![(0.0, 1.0)]
            } else {
                clip_segment_outside_gaps(a, b, cx, cy, half, effective_mode)
            };

            for (t0, t1) in kept_intervals {
                let p0 = Point2::new(a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0);
                let p1 = Point2::new(a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1);
                if p0.distance_to(&p1) < 1e-5 {
                    continue;
                }
                if let Some(last) = current.last() {
                    if last.distance_to(&p0) <= 1e-4 {
                        current.push(p1);
                    } else {
                        if current.len() >= 2 {
                            pieces.push(std::mem::take(&mut current));
                        } else {
                            current.clear();
                        }
                        current.push(p0);
                        current.push(p1);
                    }
                } else {
                    current.push(p0);
                    current.push(p1);
                }
            }
        }

        if current.len() >= 2 {
            pieces.push(current);
        }

        if was_closed && pieces.len() >= 2 {
            let first_start = pieces[0][0];
            let last_end = *pieces.last().unwrap().last().unwrap();
            if first_start.distance_to(&last_end) <= 1e-4 {
                let mut last_piece = pieces.pop().unwrap();
                let first_piece = pieces.remove(0);
                last_piece.extend(first_piece.into_iter().skip(1));
                pieces.insert(0, last_piece);
            }
        }

        out_paths.extend(pieces);
    }

    out_paths
}

fn offset_closed_contour(
    contour: Vec<[f64; 2]>,
    offset_val: f64,
    simplify_tolerance: f64,
) -> Vec<Vec<Point2>> {
    if contour.len() < 3 {
        return Vec::new();
    }
    let ccw = ensure_ccw(contour);
    let mut out = Vec::new();
    if offset_val.abs() <= 1e-6 {
        let mut pts: Vec<Point2> = ccw.iter().map(|p| Point2::new(p[0], p[1])).collect();
        pts.push(pts[0]);
        let simplified = simplify_closed_path(&pts, simplify_tolerance);
        if simplified.len() >= 4 {
            out.push(simplified);
        }
        return out;
    }

    let shape = vec![vec![ccw]];
    let mut style = OutlineStyle::new(offset_val);
    style.join = LineJoin::Round(0.2);
    let offset_shapes = shape.outline_as::<i64>(&style);
    for s in offset_shapes {
        for c in s {
            if c.len() < 3 {
                continue;
            }
            let mut pts: Vec<Point2> = c.iter().map(|p| Point2::new(p[0], p[1])).collect();
            pts.push(pts[0]);
            let simplified = simplify_closed_path(&pts, simplify_tolerance);
            if simplified.len() >= 4 {
                out.push(simplified);
            }
        }
    }
    out
}

/// 基板外形（Edge_Cuts）のカットパスを生成する（外側・内側・マージン・保持タブ対応）
pub fn generate_edge_cuts_paths(
    geometry: &Geometry,
    mode: EdgeCutMode,
    tool_diameter: f64,
    margin: f64,
    gap_mode: EdgeGapMode,
    gap_size: f64,
    arc_resolution: f64,
    simplify_tolerance: f64,
) -> Vec<Vec<Point2>> {
    let mut chains = chain_edge_geometry(geometry, arc_resolution, 0.02);

    for circle in &geometry.circles {
        if circle.radius > 1e-5 {
            let steps = ((2.0 * PI * circle.radius / arc_resolution.max(0.01)).ceil() as usize).clamp(16, 128);
            let mut pts = Vec::with_capacity(steps + 1);
            for i in 0..=steps {
                let ang = 2.0 * PI * (i as f64) / (steps as f64);
                pts.push(Point2::new(
                    circle.center.x + circle.radius * ang.cos(),
                    circle.center.y + circle.radius * ang.sin(),
                ));
            }
            chains.push(pts);
        }
    }

    for poly in &geometry.polygons {
        if poly.points.len() >= 3 {
            let mut pts = poly.points.clone();
            if pts.first().unwrap().distance_to(pts.last().unwrap()) > 1e-4 {
                pts.push(pts[0]);
            }
            chains.push(pts);
        }
    }

    let extra_margin = margin.max(0.0);
    let need_offset = !matches!(mode, EdgeCutMode::Raw | EdgeCutMode::OnPath) || extra_margin > 1e-6;
    let need_gaps = gap_mode != EdgeGapMode::None && gap_size > 0.0;

    if !need_offset && !need_gaps {
        return chains
            .into_iter()
            .map(|c| simplify_open_path(&c, simplify_tolerance))
            .filter(|c| c.len() >= 2)
            .collect();
    }

    let mut closed_shapes: ShapesF64 = Vec::new();
    let mut open_paths: Vec<Vec<Point2>> = Vec::new();

    for chain in chains {
        if chain.len() >= 3 && chain.first().unwrap().distance_to(chain.last().unwrap()) < 0.05 {
            let contour: Vec<[f64; 2]> = chain[..chain.len() - 1]
                .iter()
                .map(|p| [p.x, p.y])
                .collect();
            if contour.len() >= 3 {
                closed_shapes.push(vec![ensure_ccw(contour)]);
            }
        } else if chain.len() >= 2 {
            open_paths.push(simplify_open_path(&chain, simplify_tolerance));
        }
    }

    let mut outer_paths: Vec<Vec<Point2>> = Vec::new();
    let mut hole_paths: Vec<Vec<Point2>> = Vec::new();

    if !closed_shapes.is_empty() {
        let empty: ShapesF64 = Vec::new();
        let normalized =
            closed_shapes.overlay_as::<i64>(&empty, OverlayRule::Union, FillRule::EvenOdd);

        let (outer_offset, hole_offset) = if !need_offset {
            (0.0, 0.0)
        } else {
            match mode {
                EdgeCutMode::Outside => (tool_diameter * 0.5 + extra_margin, -(tool_diameter * 0.5 + extra_margin)),
                EdgeCutMode::Inside => (-(tool_diameter * 0.5 + extra_margin), tool_diameter * 0.5 + extra_margin),
                EdgeCutMode::OnPath | EdgeCutMode::Raw => (extra_margin, -extra_margin),
            }
        };

        for shape in normalized {
            for (idx, contour) in shape.into_iter().enumerate() {
                if idx == 0 {
                    outer_paths.extend(offset_closed_contour(contour, outer_offset, simplify_tolerance));
                } else {
                    hole_paths.extend(offset_closed_contour(contour, hole_offset, simplify_tolerance));
                }
            }
        }
    }

    if need_gaps {
        outer_paths = apply_edge_gaps(outer_paths, gap_mode, gap_size + tool_diameter.max(0.0));
    }

    let mut result = outer_paths;
    result.extend(hole_paths);
    result.extend(open_paths);
    result
}
