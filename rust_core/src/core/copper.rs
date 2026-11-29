//! AltairCAM (src/core/toolpath.rs) より抽出した統合銅箔領域・アイソレーション・線分間引きロジック

use std::f64::consts::PI;

use i_overlay::core::fill_rule::FillRule;
use i_overlay::core::overlay_rule::OverlayRule;
use i_overlay::float::single::SingleFloatOverlay;
use i_overlay::mesh::float::outline::offset::OutlineOffset;
use i_overlay::mesh::float::stroke::offset::StrokeOffset;
use i_overlay::mesh::float::style::{LineCap, LineJoin, OutlineStyle, StrokeStyle};

use crate::core::geometry::{
    ArcSegment, CircleShape, DrawRef, Geometry, Point2, Polarity, PolygonShape, Segment,
};
use crate::core::gerber::GerberParser;

pub type ShapesF64 = Vec<Vec<Vec<[f64; 2]>>>;

/// 輪郭の符号付き面積を計算する（正なら反時計回り、負なら時計回り）
fn contour_signed_area(pts: &[[f64; 2]]) -> f64 {
    if pts.len() < 3 {
        return 0.0;
    }
    let mut area = 0.0;
    for i in 0..pts.len() {
        let j = (i + 1) % pts.len();
        area += pts[i][0] * pts[j][1] - pts[j][0] * pts[i][1];
    }
    area * 0.5
}

/// 輪郭を必ず反時計回りに正規化する
pub(crate) fn ensure_ccw(mut pts: Vec<[f64; 2]>) -> Vec<[f64; 2]> {
    if contour_signed_area(&pts) < 0.0 {
        pts.reverse();
    }
    pts
}

fn point_to_segment_distance(p: Point2, a: Point2, b: Point2) -> f64 {
    let dx = b.x - a.x;
    let dy = b.y - a.y;
    let len_sq = dx * dx + dy * dy;
    if len_sq < 1e-12 {
        return p.distance_to(&a);
    }
    let t = (((p.x - a.x) * dx + (p.y - a.y) * dy) / len_sq).clamp(0.0, 1.0);
    let proj = Point2::new(a.x + t * dx, a.y + t * dy);
    p.distance_to(&proj)
}

pub(crate) fn rdp_recursive(pts: &[Point2], tol: f64) -> Vec<Point2> {
    if pts.len() <= 2 {
        return pts.to_vec();
    }
    let start = pts[0];
    let end = pts[pts.len() - 1];
    let mut max_dist = 0.0;
    let mut max_idx = 0;

    for (i, &p) in pts.iter().enumerate().skip(1).take(pts.len() - 2) {
        let d = point_to_segment_distance(p, start, end);
        if d > max_dist {
            max_dist = d;
            max_idx = i;
        }
    }

    if max_dist > tol {
        let mut left = rdp_recursive(&pts[..=max_idx], tol);
        let right = rdp_recursive(&pts[max_idx..], tol);
        left.pop();
        left.extend(right);
        left
    } else {
        vec![start, end]
    }
}

/// Ramer-Douglas-Peucker アルゴリズムで閉ループパスを簡潔化する
pub(crate) fn simplify_closed_path(pts: &[Point2], tol: f64) -> Vec<Point2> {
    if pts.len() <= 4 || tol <= 0.0 {
        return pts.to_vec();
    }
    // 始点から最も遠い点で2分割してからそれぞれ RDP にかけることで閉ループが2点に潰れるのを防ぐ
    let start = pts[0];
    let mut far_idx = pts.len() / 2;
    let mut far_dist = -1.0;
    for (i, &p) in pts.iter().enumerate().skip(1).take(pts.len() - 2) {
        let d = start.distance_to(&p);
        if d > far_dist {
            far_dist = d;
            far_idx = i;
        }
    }
    if far_dist < tol * 2.0 {
        return Vec::new();
    }
    let mut first_half = rdp_recursive(&pts[..=far_idx], tol);
    let second_half = rdp_recursive(&pts[far_idx..], tol);
    first_half.pop();
    first_half.extend(second_half);
    first_half
}

/// Ramer-Douglas-Peucker アルゴリズムで開パスを簡潔化する
pub(crate) fn simplify_open_path(pts: &[Point2], tol: f64) -> Vec<Point2> {
    if pts.len() <= 2 || tol <= 0.0 {
        return pts.to_vec();
    }
    rdp_recursive(pts, tol)
}

fn segment_to_shapes(seg: &Segment) -> ShapesF64 {
    let w = if seg.width > 1e-4 { seg.width } else { 0.01 };
    let path = [[seg.start.x, seg.start.y], [seg.end.x, seg.end.y]];
    let style = StrokeStyle::new(w)
        .start_cap(LineCap::Round(0.25))
        .end_cap(LineCap::Round(0.25))
        .line_join(LineJoin::Round(0.25));
    let mut out = Vec::new();
    for mut shape in path.stroke_as::<i64>(style, false) {
        if let Some(outer) = shape.first_mut() {
            *outer = ensure_ccw(std::mem::take(outer));
        }
        out.push(shape);
    }
    out
}

fn arc_to_shapes(arc: &ArcSegment, arc_resolution: f64) -> ShapesF64 {
    let pts = GerberParser::sample_arc_points(
        arc.start,
        arc.end,
        arc.center,
        arc.clockwise,
        arc_resolution,
    );
    if pts.len() < 2 {
        return Vec::new();
    }
    let coords: Vec<[f64; 2]> = pts.iter().map(|p| [p.x, p.y]).collect();
    let w = if arc.width > 1e-4 { arc.width } else { 0.01 };
    let style = StrokeStyle::new(w)
        .start_cap(LineCap::Round(0.25))
        .end_cap(LineCap::Round(0.25))
        .line_join(LineJoin::Round(0.25));
    let mut out = Vec::new();
    for mut shape in coords.stroke_as::<i64>(style, false) {
        if let Some(outer) = shape.first_mut() {
            *outer = ensure_ccw(std::mem::take(outer));
        }
        out.push(shape);
    }
    out
}

fn circle_to_shapes(circle: &CircleShape, arc_resolution: f64) -> ShapesF64 {
    if circle.radius <= 1e-5 {
        return Vec::new();
    }
    let steps = ((2.0 * PI * circle.radius / arc_resolution).ceil() as usize).clamp(16, 64);
    let mut contour = Vec::with_capacity(steps);
    for i in 0..steps {
        let ang = 2.0 * PI * (i as f64) / (steps as f64);
        contour.push([
            circle.center.x + circle.radius * ang.cos(),
            circle.center.y + circle.radius * ang.sin(),
        ]);
    }
    vec![vec![ensure_ccw(contour)]]
}

fn polygon_to_shapes(poly: &PolygonShape) -> ShapesF64 {
    if poly.points.len() < 3 {
        return Vec::new();
    }
    let contour: Vec<[f64; 2]> = poly.points.iter().map(|p| [p.x, p.y]).collect();
    vec![vec![ensure_ccw(contour)]]
}

fn apply_polarity_batch(unified: ShapesF64, polarity: Polarity, batch: ShapesF64) -> ShapesF64 {
    if batch.is_empty() {
        return unified;
    }
    let empty: ShapesF64 = Vec::new();
    match polarity {
        Polarity::Dark => {
            if unified.is_empty() {
                batch.overlay_as::<i64>(&empty, OverlayRule::Union, FillRule::Positive)
            } else {
                unified.overlay_as::<i64>(&batch, OverlayRule::Union, FillRule::Positive)
            }
        }
        Polarity::Clear => {
            if unified.is_empty() {
                unified
            } else {
                let unified_clear =
                    batch.overlay_as::<i64>(&empty, OverlayRule::Union, FillRule::Positive);
                unified.overlay_as::<i64>(&unified_clear, OverlayRule::Difference, FillRule::Positive)
            }
        }
    }
}

/// ガーバー幾何データから統一銅箔領域（RS-274X 描画順の Dark 結合・Clear 除外）を構築する
pub fn build_unified_copper_shapes(geometry: &Geometry, arc_resolution: f64) -> ShapesF64 {
    if !geometry.draw_order.is_empty() {
        let mut unified: ShapesF64 = Vec::new();
        let mut batch_pol: Option<Polarity> = None;
        let mut batch_shapes: ShapesF64 = Vec::new();

        for &draw_ref in &geometry.draw_order {
            let (pol, shapes) = match draw_ref {
                DrawRef::Segment(idx) => match geometry.segments.get(idx) {
                    Some(seg) => (seg.polarity, segment_to_shapes(seg)),
                    None => continue,
                },
                DrawRef::Arc(idx) => match geometry.arcs.get(idx) {
                    Some(arc) => (arc.polarity, arc_to_shapes(arc, arc_resolution)),
                    None => continue,
                },
                DrawRef::Circle(idx) => match geometry.circles.get(idx) {
                    Some(c) => (c.polarity, circle_to_shapes(c, arc_resolution)),
                    None => continue,
                },
                DrawRef::Polygon(idx) => match geometry.polygons.get(idx) {
                    Some(poly) => (poly.polarity, polygon_to_shapes(poly)),
                    None => continue,
                },
            };

            if shapes.is_empty() {
                continue;
            }
            if batch_pol != Some(pol) {
                if let Some(prev_pol) = batch_pol {
                    unified = apply_polarity_batch(unified, prev_pol, std::mem::take(&mut batch_shapes));
                }
                batch_pol = Some(pol);
            }
            batch_shapes.extend(shapes);
        }

        if let Some(last_pol) = batch_pol {
            unified = apply_polarity_batch(unified, last_pol, batch_shapes);
        }
        return unified;
    }

    // draw_order が未設定の直接構築データ向けフォールバック
    let mut dark_shapes: ShapesF64 = Vec::new();
    let mut clear_shapes: ShapesF64 = Vec::new();

    for seg in &geometry.segments {
        let shapes = segment_to_shapes(seg);
        match seg.polarity {
            Polarity::Dark => dark_shapes.extend(shapes),
            Polarity::Clear => clear_shapes.extend(shapes),
        }
    }
    for arc in &geometry.arcs {
        let shapes = arc_to_shapes(arc, arc_resolution);
        match arc.polarity {
            Polarity::Dark => dark_shapes.extend(shapes),
            Polarity::Clear => clear_shapes.extend(shapes),
        }
    }
    for circle in &geometry.circles {
        let shapes = circle_to_shapes(circle, arc_resolution);
        match circle.polarity {
            Polarity::Dark => dark_shapes.extend(shapes),
            Polarity::Clear => clear_shapes.extend(shapes),
        }
    }
    for poly in &geometry.polygons {
        let shapes = polygon_to_shapes(poly);
        match poly.polarity {
            Polarity::Dark => dark_shapes.extend(shapes),
            Polarity::Clear => clear_shapes.extend(shapes),
        }
    }

    let unified = apply_polarity_batch(Vec::new(), Polarity::Dark, dark_shapes);
    apply_polarity_batch(unified, Polarity::Clear, clear_shapes)
}

fn shapes_to_closed_contours(shapes: ShapesF64, simplify_tolerance: f64) -> Vec<Vec<Point2>> {
    let mut result = Vec::new();
    for shape in shapes {
        for contour in shape {
            if contour.len() < 3 {
                continue;
            }
            let mut pts: Vec<Point2> = contour.iter().map(|p| Point2::new(p[0], p[1])).collect();
            // 閉ループとして最初の点を末尾に追加
            pts.push(pts[0]);
            let simplified = simplify_closed_path(&pts, simplify_tolerance);
            if simplified.len() >= 4 {
                result.push(simplified);
            }
        }
    }
    result
}

/// 銅箔層の元輪郭（オフセット 0）を生成する（線分間引き対応）
pub fn generate_copper_contours(
    geometry: &Geometry,
    arc_resolution: f64,
    simplify_tolerance: f64,
) -> Vec<Vec<Point2>> {
    let unified = build_unified_copper_shapes(geometry, arc_resolution);
    if unified.is_empty() {
        return Vec::new();
    }
    shapes_to_closed_contours(unified, simplify_tolerance)
}

/// 銅箔層のアイソレーションルーティング輪郭を生成する（複数周回・線分間引き対応）
pub fn generate_isolation_contours(
    geometry: &Geometry,
    tool_diameter: f64,
    passes: usize,
    overlap: f64,
    arc_resolution: f64,
    simplify_tolerance: f64,
) -> Vec<Vec<Point2>> {
    let unified = build_unified_copper_shapes(geometry, arc_resolution);
    if unified.is_empty() {
        return Vec::new();
    }

    let pass_count = passes.max(1);
    let overlap_clamped = overlap.clamp(0.0, 0.8);
    let step_dist = tool_diameter * (1.0 - overlap_clamped);
    let mut contours = Vec::new();

    for pass_idx in 0..pass_count {
        let offset = tool_diameter * 0.5 + (pass_idx as f64) * step_dist;
        let mut style = OutlineStyle::new(offset);
        style.join = LineJoin::Round(0.2);

        let offset_shapes = unified.outline_as::<i64>(&style);
        contours.extend(shapes_to_closed_contours(offset_shapes, simplify_tolerance));
    }

    contours
}
