//! RS-274X ガーバーファイルパーサー

use std::collections::{HashMap, HashSet};
use std::f64::consts::PI;
use std::fs;
use std::path::Path;

use crate::core::geometry::{
    ArcSegment, CircleShape, Geometry, Point2, Polarity, PolygonShape, Segment,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ZeroSuppression {
    Leading,
    Trailing,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Notation {
    Absolute,
    Incremental,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Unit {
    Mm,
    Inch,
}

#[derive(Debug, Clone)]
enum Aperture {
    Circle {
        diameter: f64,
        hole_diameter: f64,
    },
    Rectangle {
        width: f64,
        height: f64,
        hole_diameter: f64,
    },
    Obround {
        width: f64,
        height: f64,
        hole_diameter: f64,
    },
    Polygon {
        outer_diameter: f64,
        vertices: usize,
        rotation_deg: f64,
        hole_diameter: f64,
    },
    Macro {
        primitives: Vec<MacroPrimitive>,
    },
}

impl Aperture {
    /// 線幅として使用する場合の代表太さ（mm換算済み）
    fn stroke_width(&self) -> f64 {
        match self {
            Aperture::Circle { diameter, .. } => *diameter,
            Aperture::Rectangle { width, height, .. } => width.max(*height),
            Aperture::Obround { width, height, .. } => width.min(*height),
            Aperture::Polygon { outer_diameter, .. } => *outer_diameter,
            Aperture::Macro { .. } => 0.1,
        }
    }
}

#[derive(Debug, Clone)]
enum MacroPrimitive {
    Circle {
        exposure: bool,
        diameter: f64,
        center: Point2,
        rotation_deg: f64,
    },
    Outline {
        exposure: bool,
        points: Vec<Point2>,
        rotation_deg: f64,
    },
    Polygon {
        exposure: bool,
        vertices: usize,
        center: Point2,
        diameter: f64,
        rotation_deg: f64,
    },
    VectorLine {
        exposure: bool,
        width: f64,
        start: Point2,
        end: Point2,
        rotation_deg: f64,
    },
    CenterLine {
        exposure: bool,
        width: f64,
        height: f64,
        center: Point2,
        rotation_deg: f64,
    },
}

pub struct GerberParser {
    geometry: Geometry,
    fmt_x_int: usize,
    fmt_x_dec: usize,
    fmt_y_int: usize,
    fmt_y_dec: usize,
    zero_suppression: ZeroSuppression,
    notation: Notation,
    unit: Unit,
    polarity: Polarity,

    apertures: HashMap<i32, Aperture>,
    macros: HashMap<String, Vec<String>>,
    current_aperture: i32,

    x: f64,
    y: f64,
    op_mode: i32, // 1=D01, 2=D02, 3=D03
    interp_mode: i32, // 1=G01, 2=G02, 3=G03
    multi_quadrant: bool,

    region_mode: bool,
    region_points: Vec<Point2>,

    warnings: Vec<String>,
    warned_commands: HashSet<String>,
}

impl GerberParser {
    pub fn new() -> Self {
        Self {
            geometry: Geometry::new(),
            fmt_x_int: 4,
            fmt_x_dec: 6,
            fmt_y_int: 4,
            fmt_y_dec: 6,
            zero_suppression: ZeroSuppression::Leading,
            notation: Notation::Absolute,
            unit: Unit::Mm,
            polarity: Polarity::Dark,
            apertures: HashMap::new(),
            macros: HashMap::new(),
            current_aperture: 0,
            x: 0.0,
            y: 0.0,
            op_mode: 2,
            interp_mode: 1,
            multi_quadrant: true,
            region_mode: false,
            region_points: Vec::new(),
            warnings: Vec::new(),
            warned_commands: HashSet::new(),
        }
    }

    pub fn parse_file<P: AsRef<Path>>(path: P) -> Result<Geometry, String> {
        let (geometry, _) = Self::parse_file_with_warnings(path)?;
        Ok(geometry)
    }

    pub fn parse_file_with_warnings<P: AsRef<Path>>(
        path: P,
    ) -> Result<(Geometry, Vec<String>), String> {
        let bytes = fs::read(path.as_ref())
            .map_err(|e| format!("ファイルの読み込みに失敗しました: {}", e))?;
        let content = String::from_utf8_lossy(&bytes);
        let mut parser = Self::new();
        parser.parse_checked_with_warnings(&content)
    }

    pub fn parse(&mut self, content: &str) -> Geometry {
        self.parse_checked(content).unwrap_or_default()
    }

    pub fn parse_checked(&mut self, content: &str) -> Result<Geometry, String> {
        let (geometry, _) = self.parse_checked_with_warnings(content)?;
        Ok(geometry)
    }

    pub fn parse_checked_with_warnings(
        &mut self,
        content: &str,
    ) -> Result<(Geometry, Vec<String>), String> {
        let commands = Self::split_commands_with_lines(content);

        for (line_no, cmd) in commands {
            let trimmed = cmd.trim();
            if trimmed.is_empty() {
                continue;
            }
            if trimmed.starts_with('%') && trimmed.ends_with('%') && trimmed.len() >= 2 {
                self.parse_extended_block(&trimmed[1..trimmed.len() - 1], line_no)?;
            } else {
                self.parse_command(trimmed, line_no)?;
            }
        }

        if self.region_mode && self.region_points.len() >= 3 {
            let pts = std::mem::take(&mut self.region_points);
            self.geometry.push_polygon(PolygonShape {
                points: pts,
                polarity: self.polarity,
            });
            self.region_mode = false;
        }

        Ok((
            std::mem::take(&mut self.geometry),
            std::mem::take(&mut self.warnings),
        ))
    }

    fn split_commands_with_lines(content: &str) -> Vec<(usize, String)> {
        let mut commands = Vec::new();
        let mut buffer = String::new();
        let mut in_extended = false;
        let mut current_line = 1usize;
        let mut cmd_start_line = 1usize;

        for ch in content.chars() {
            if ch == '\n' {
                current_line += 1;
            }
            if ch == '%' {
                if in_extended {
                    buffer.push(ch);
                    commands.push((cmd_start_line, std::mem::take(&mut buffer)));
                    in_extended = false;
                } else {
                    if !buffer.trim().is_empty() {
                        commands.push((cmd_start_line, std::mem::take(&mut buffer)));
                    } else {
                        buffer.clear();
                    }
                    cmd_start_line = current_line;
                    buffer.push(ch);
                    in_extended = true;
                }
            } else if ch == '*' && !in_extended {
                if buffer.trim().is_empty() {
                    cmd_start_line = current_line;
                }
                buffer.push(ch);
                commands.push((cmd_start_line, std::mem::take(&mut buffer)));
            } else if ch != '\r' && ch != '\n' || in_extended {
                if buffer.trim().is_empty() && !ch.is_whitespace() {
                    cmd_start_line = current_line;
                }
                buffer.push(ch);
            }
        }

        if !buffer.trim().is_empty() {
            commands.push((cmd_start_line, buffer));
        }
        commands
    }

    fn unit_scale(&self) -> f64 {
        match self.unit {
            Unit::Mm => 1.0,
            Unit::Inch => 25.4,
        }
    }

    fn parse_extended_block(&mut self, block: &str, line_no: usize) -> Result<(), String> {
        // アパーチャマクロ (%AMname*...%) はブロック全体で1つの定義になる
        let trimmed = block.trim();
        if let Some(rest) = trimmed.strip_prefix("AM") {
            let parts: Vec<String> = rest
                .split('*')
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty())
                .collect();
            if let Some((name, body)) = parts.split_first() {
                self.macros.insert(name.clone(), body.to_vec());
            }
            return Ok(());
        }

        for stmt in block.split('*') {
            let s = stmt.trim();
            if s.is_empty() {
                continue;
            }
            if s.starts_with("FS") {
                self.parse_fs(s);
            } else if s.starts_with("MO") {
                self.parse_mo(s);
            } else if s.starts_with("LP") {
                self.parse_lp(s);
            } else if s.starts_with("ADD") {
                self.parse_add(s, line_no)?;
            } else if s.starts_with("TF")
                || s.starts_with("TA")
                || s.starts_with("TO")
                || s.starts_with("TD")
                || s.starts_with("IN")
                || s.starts_with("LN")
            {
                // Gerber X2 属性や情報コメント系は無視して問題ない
            } else if s == "LMN" {
                // ミラーなし（デフォルト）
            } else if let Some(rest) = s.strip_prefix("LR") {
                if rest.trim().parse::<f64>().ok().map(|v| v.abs() < 1e-9) != Some(true) {
                    self.push_warning("LR", line_no);
                }
            } else if let Some(rest) = s.strip_prefix("LS") {
                if rest.trim().parse::<f64>().ok().map(|v| (v - 1.0).abs() < 1e-9) != Some(true) {
                    self.push_warning("LS", line_no);
                }
            } else if let Some(rest) = s.strip_prefix("SR") {
                if !rest.trim().is_empty() {
                    self.push_warning("SR", line_no);
                }
            } else if let Some(rest) = s.strip_prefix("AB") {
                if !rest.trim().is_empty() {
                    self.push_warning("AB", line_no);
                }
            } else if matches!(s, "ASAXBY" | "IPPOS" | "MIA0B0" | "SFA1B1" | "IR0") {
                // デフォルト状態の変換命令は無視して問題ない
            } else {
                let code: String = s.chars().take(2).collect();
                let cmd_name = if code.is_empty() { s } else { code.as_str() };
                self.push_warning(cmd_name, line_no);
            }
        }
        Ok(())
    }

    fn push_warning(&mut self, cmd: &str, line_no: usize) {
        if self.warned_commands.insert(cmd.to_string()) {
            self.warnings.push(format!(
                "未対応の Gerber 拡張命令 {} を検出しました ({} 行目)。変換結果が不完全になる可能性があります。",
                cmd, line_no
            ));
        }
    }

    fn parse_fs(&mut self, stmt: &str) {
        // 例: FSLAX46Y46 または FSTIX24Y24
        if stmt.contains("LA") || stmt.contains("LI") {
            self.zero_suppression = ZeroSuppression::Leading;
        } else if stmt.contains("TA") || stmt.contains("TI") {
            self.zero_suppression = ZeroSuppression::Trailing;
        }
        if stmt.contains('I') {
            self.notation = Notation::Incremental;
        } else if stmt.contains('A') {
            self.notation = Notation::Absolute;
        }

        if let Some(xpos) = stmt.find('X') {
            let digits: String = stmt[xpos + 1..]
                .chars()
                .take_while(|c| c.is_ascii_digit())
                .collect();
            if digits.len() >= 2 {
                if let (Ok(i), Ok(d)) = (digits[0..1].parse::<usize>(), digits[1..2].parse::<usize>())
                {
                    self.fmt_x_int = i;
                    self.fmt_x_dec = d;
                    self.fmt_y_int = i;
                    self.fmt_y_dec = d;
                }
            }
        }
        if let Some(ypos) = stmt.find('Y') {
            let digits: String = stmt[ypos + 1..]
                .chars()
                .take_while(|c| c.is_ascii_digit())
                .collect();
            if digits.len() >= 2 {
                if let (Ok(i), Ok(d)) = (digits[0..1].parse::<usize>(), digits[1..2].parse::<usize>())
                {
                    self.fmt_y_int = i;
                    self.fmt_y_dec = d;
                }
            }
        }
    }

    fn parse_mo(&mut self, stmt: &str) {
        if stmt.contains("IN") {
            self.unit = Unit::Inch;
        } else if stmt.contains("MM") {
            self.unit = Unit::Mm;
        }
    }

    fn parse_lp(&mut self, stmt: &str) {
        if stmt.ends_with('C') {
            self.polarity = Polarity::Clear;
        } else {
            self.polarity = Polarity::Dark;
        }
    }

    fn parse_add(&mut self, stmt: &str, line_no: usize) -> Result<(), String> {
        // ADD<D-code><Type>,<params...>
        let rest = match stmt.strip_prefix("ADD") {
            Some(r) => r,
            None => return Ok(()),
        };
        let num_len = rest.chars().take_while(|c| c.is_ascii_digit()).count();
        if num_len == 0 {
            return Err(format!("Gerber {} 行目: アパーチャ番号が不正です: {}", line_no, stmt));
        }
        let code: i32 = rest[..num_len]
            .parse()
            .map_err(|_| format!("Gerber {} 行目: アパーチャ番号が不正です: {}", line_no, stmt))?;
        let tail = &rest[num_len..];
        let (name, params_str) = match tail.find(',') {
            Some(idx) => (&tail[..idx], &tail[idx + 1..]),
            None => (tail, ""),
        };

        let scale = self.unit_scale();
        let mut params = Vec::new();
        for tok in params_str.split('X').filter(|s| !s.is_empty()) {
            let v = tok.parse::<f64>().map_err(|_| {
                format!(
                    "Gerber {} 行目: アパーチャ定義の数値が不正です: {}",
                    line_no, stmt
                )
            })?;
            if !v.is_finite() {
                return Err(format!(
                    "Gerber {} 行目: アパーチャ定義の数値が不正です: {}",
                    line_no, stmt
                ));
            }
            params.push(v);
        }

        let aperture = match name {
            "C" => {
                let d = params.first().copied().unwrap_or(0.0) * scale;
                let hole = params.get(1).copied().unwrap_or(0.0) * scale;
                Aperture::Circle {
                    diameter: d,
                    hole_diameter: hole,
                }
            }
            "R" => {
                let w = params.first().copied().unwrap_or(0.0) * scale;
                let h = params.get(1).copied().unwrap_or(w / scale) * scale;
                let hole = params.get(2).copied().unwrap_or(0.0) * scale;
                Aperture::Rectangle {
                    width: w,
                    height: h,
                    hole_diameter: hole,
                }
            }
            "O" => {
                let w = params.first().copied().unwrap_or(0.0) * scale;
                let h = params.get(1).copied().unwrap_or(w / scale) * scale;
                let hole = params.get(2).copied().unwrap_or(0.0) * scale;
                Aperture::Obround {
                    width: w,
                    height: h,
                    hole_diameter: hole,
                }
            }
            "P" => {
                let od = params.first().copied().unwrap_or(0.0) * scale;
                let v = params.get(1).copied().unwrap_or(4.0).round().max(3.0) as usize;
                let rot = params.get(2).copied().unwrap_or(0.0);
                let hole = params.get(3).copied().unwrap_or(0.0) * scale;
                Aperture::Polygon {
                    outer_diameter: od,
                    vertices: v,
                    rotation_deg: rot,
                    hole_diameter: hole,
                }
            }
            macro_name => {
                if let Some(lines) = self.macros.get(macro_name).cloned() {
                    let primitives = Self::instantiate_macro(&lines, &params, scale, line_no)?;
                    Aperture::Macro { primitives }
                } else {
                    let d = params.first().copied().unwrap_or(0.1) * scale;
                    Aperture::Circle {
                        diameter: d,
                        hole_diameter: 0.0,
                    }
                }
            }
        };

        self.apertures.insert(code, aperture);
        Ok(())
    }

    fn instantiate_macro(
        lines: &[String],
        params: &[f64],
        scale: f64,
        line_no: usize,
    ) -> Result<Vec<MacroPrimitive>, String> {
        let mut primitives = Vec::new();
        let mut vars: HashMap<usize, f64> = HashMap::new();
        for (i, &val) in params.iter().enumerate() {
            vars.insert(i + 1, val);
        }

        for line in lines {
            let s = line.trim();
            if s.is_empty() || s.starts_with("0 ") || s == "0" {
                continue;
            }
            // ローカル変数定義 $n=...
            if s.starts_with('$') {
                if let Some(eq) = s.find('=') {
                    if let Ok(idx) = s[1..eq].trim().parse::<usize>() {
                        let val = Self::eval_macro_expr(&s[eq + 1..], &vars, line_no)?;
                        vars.insert(idx, val);
                    }
                    continue;
                }
            }

            let mut fields = Vec::new();
            for f in s.split(',') {
                fields.push(Self::eval_macro_expr(f.trim(), &vars, line_no)?);
            }

            if fields.is_empty() {
                continue;
            }
            let code = fields[0].round() as i32;
            match code {
                1 => {
                    // Circle: 1, exposure, diameter, cx, cy [, rot]
                    if fields.len() >= 5 {
                        primitives.push(MacroPrimitive::Circle {
                            exposure: fields[1] > 0.5,
                            diameter: fields[2] * scale,
                            center: Point2::new(fields[3] * scale, fields[4] * scale),
                            rotation_deg: fields.get(5).copied().unwrap_or(0.0),
                        });
                    }
                }
                4 => {
                    // Outline: 4, exposure, num_vertices, x0, y0, ..., xn, yn, rot
                    if fields.len() >= 6 {
                        let exposure = fields[1] > 0.5;
                        let n_verts = fields[2].round().max(0.0) as usize;
                        // 頂点数は始点+n_verts点の場合と、閉じたn_verts+1点の場合がある
                        let coord_start = 3;
                        let mut pts = Vec::new();
                        let max_pairs = (fields.len().saturating_sub(coord_start + 1)) / 2;
                        let count = n_verts.min(max_pairs);
                        for i in 0..count {
                            let x = fields[coord_start + i * 2] * scale;
                            let y = fields[coord_start + i * 2 + 1] * scale;
                            pts.push(Point2::new(x, y));
                        }
                        let rot_idx = coord_start + (n_verts + 1) * 2;
                        let rotation_deg = if rot_idx < fields.len() {
                            fields[rot_idx]
                        } else {
                            *fields.last().unwrap_or(&0.0)
                        };
                        if pts.len() >= 3 {
                            primitives.push(MacroPrimitive::Outline {
                                exposure,
                                points: pts,
                                rotation_deg,
                            });
                        }
                    }
                }
                5 => {
                    // Polygon: 5, exposure, vertices, cx, cy, diameter, rot
                    if fields.len() >= 7 {
                        primitives.push(MacroPrimitive::Polygon {
                            exposure: fields[1] > 0.5,
                            vertices: fields[2].round().max(3.0) as usize,
                            center: Point2::new(fields[3] * scale, fields[4] * scale),
                            diameter: fields[5] * scale,
                            rotation_deg: fields[6],
                        });
                    }
                }
                20 => {
                    // Vector Line: 20, exposure, width, sx, sy, ex, ey, rot
                    if fields.len() >= 8 {
                        primitives.push(MacroPrimitive::VectorLine {
                            exposure: fields[1] > 0.5,
                            width: fields[2] * scale,
                            start: Point2::new(fields[3] * scale, fields[4] * scale),
                            end: Point2::new(fields[5] * scale, fields[6] * scale),
                            rotation_deg: fields[7],
                        });
                    }
                }
                21 => {
                    // Center Line: 21, exposure, width, height, cx, cy, rot
                    if fields.len() >= 7 {
                        primitives.push(MacroPrimitive::CenterLine {
                            exposure: fields[1] > 0.5,
                            width: fields[2] * scale,
                            height: fields[3] * scale,
                            center: Point2::new(fields[4] * scale, fields[5] * scale),
                            rotation_deg: fields[6],
                        });
                    }
                }
                _ => {}
            }
        }
        Ok(primitives)
    }

    fn eval_macro_expr(expr: &str, vars: &HashMap<usize, f64>, line_no: usize) -> Result<f64, String> {
        // $n を数値置換してから簡易四則演算を評価
        let mut resolved = String::new();
        let chars: Vec<char> = expr.chars().collect();
        let mut i = 0;
        while i < chars.len() {
            if chars[i] == '$' {
                i += 1;
                let mut num_str = String::new();
                while i < chars.len() && chars[i].is_ascii_digit() {
                    num_str.push(chars[i]);
                    i += 1;
                }
                if num_str.is_empty() {
                    return Err(format!(
                        "Gerber {} 行目: アパーチャマクロ式が不正です: {}",
                        line_no, expr
                    ));
                }
                let idx = num_str.parse::<usize>().unwrap_or(0);
                let val = vars.get(&idx).copied().unwrap_or(0.0);
                if val < 0.0 {
                    resolved.push_str(&format!("({:.8})", val));
                } else {
                    resolved.push_str(&format!("{:.8}", val));
                }
            } else if chars[i] == 'x' || chars[i] == 'X' {
                resolved.push('*');
                i += 1;
            } else {
                resolved.push(chars[i]);
                i += 1;
            }
        }
        Self::eval_arithmetic(&resolved, line_no, expr)
    }

    fn eval_arithmetic(s: &str, line_no: usize, orig_expr: &str) -> Result<f64, String> {
        let s = s.trim();
        if s.is_empty() {
            return Err(format!(
                "Gerber {} 行目: アパーチャマクロ式が空または不正です: {}",
                line_no, orig_expr
            ));
        }
        if let Ok(v) = s.parse::<f64>() {
            if v.is_finite() {
                return Ok(v);
            }
            return Err(format!(
                "Gerber {} 行目: アパーチャマクロ式が非有限値です: {}",
                line_no, orig_expr
            ));
        }
        // 加減算（右から探して単項符号を避ける）
        let bytes = s.as_bytes();
        let mut depth = 0i32;
        for idx in (1..bytes.len()).rev() {
            match bytes[idx] {
                b')' => depth += 1,
                b'(' => depth -= 1,
                b'+' | b'-' if depth == 0 => {
                    let prev = bytes[idx - 1];
                    if prev != b'+' && prev != b'-' && prev != b'*' && prev != b'/' && prev != b'e' && prev != b'E' {
                        let lhs = Self::eval_arithmetic(&s[..idx], line_no, orig_expr)?;
                        let rhs = Self::eval_arithmetic(&s[idx + 1..], line_no, orig_expr)?;
                        return Ok(if bytes[idx] == b'+' { lhs + rhs } else { lhs - rhs });
                    }
                }
                _ => {}
            }
        }
        depth = 0;
        for idx in (1..bytes.len()).rev() {
            match bytes[idx] {
                b')' => depth += 1,
                b'(' => depth -= 1,
                b'*' | b'/' if depth == 0 => {
                    let lhs = Self::eval_arithmetic(&s[..idx], line_no, orig_expr)?;
                    let rhs = Self::eval_arithmetic(&s[idx + 1..], line_no, orig_expr)?;
                    return if bytes[idx] == b'*' {
                        Ok(lhs * rhs)
                    } else if rhs.abs() > 1e-12 {
                        Ok(lhs / rhs)
                    } else {
                        Err(format!(
                            "Gerber {} 行目: アパーチャマクロ式でゼロ除算が発生しました: {}",
                            line_no, orig_expr
                        ))
                    };
                }
                _ => {}
            }
        }
        // 先頭の単項符号処理（例: -0.5, +1.0）
        if let Some(rest) = s.strip_prefix('-') {
            return Ok(-Self::eval_arithmetic(rest, line_no, orig_expr)?);
        }
        if let Some(rest) = s.strip_prefix('+') {
            return Self::eval_arithmetic(rest, line_no, orig_expr);
        }
        if s.starts_with('(') && s.ends_with(')') {
            // 先頭の '(' が末尾の ')' と対応している場合のみ外側括弧を外す
            let bytes = s.as_bytes();
            let mut d = 0i32;
            let mut encloses_all = true;
            for (i, &b) in bytes.iter().enumerate() {
                if b == b'(' {
                    d += 1;
                } else if b == b')' {
                    d -= 1;
                    if d == 0 && i < bytes.len() - 1 {
                        encloses_all = false;
                        break;
                    }
                }
            }
            if encloses_all && d == 0 {
                return Self::eval_arithmetic(&s[1..s.len() - 1], line_no, orig_expr);
            }
        }
        Err(format!(
            "Gerber {} 行目: アパーチャマクロ式が不正です: {}",
            line_no, orig_expr
        ))
    }

    /// 2次元点列の凸包（反時計回り）を計算する
    fn convex_hull(points: &[Point2]) -> Vec<Point2> {
        let mut pts: Vec<Point2> = points.to_vec();
        pts.sort_by(|a, b| {
            a.x.partial_cmp(&b.x)
                .unwrap_or(std::cmp::Ordering::Equal)
                .then_with(|| a.y.partial_cmp(&b.y).unwrap_or(std::cmp::Ordering::Equal))
        });
        pts.dedup_by(|a, b| a.distance_to(b) <= 1e-9);
        if pts.len() <= 2 {
            return pts;
        }
        let cross = |o: Point2, a: Point2, b: Point2| -> f64 {
            (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x)
        };
        let mut lower: Vec<Point2> = Vec::new();
        for &p in &pts {
            while lower.len() >= 2 && cross(lower[lower.len() - 2], lower[lower.len() - 1], p) <= 1e-12 {
                lower.pop();
            }
            lower.push(p);
        }
        let mut upper: Vec<Point2> = Vec::new();
        for &p in pts.iter().rev() {
            while upper.len() >= 2 && cross(upper[upper.len() - 2], upper[upper.len() - 1], p) <= 1e-12 {
                upper.pop();
            }
            upper.push(p);
        }
        lower.pop();
        upper.pop();
        lower.extend(upper);
        lower
    }

    fn parse_command(&mut self, cmd: &str, line_no: usize) -> Result<(), String> {
        let cmd = cmd.trim_end_matches('*').trim();
        if cmd.is_empty()
            || cmd.starts_with("G04")
            || (cmd.starts_with("G4") && !cmd.as_bytes().get(2).is_some_and(|b| b.is_ascii_digit()))
        {
            return Ok(());
        }

        let mut rest = cmd;

        // Gコードの抽出（1行に G01G75X... のように複数連結されることがある）
        while rest.starts_with('G') {
            let digits: String = rest[1..].chars().take_while(|c| c.is_ascii_digit()).collect();
            if digits.is_empty() {
                break;
            }
            if let Ok(g) = digits.parse::<i32>() {
                match g {
                    1 => self.interp_mode = 1,
                    2 => self.interp_mode = 2,
                    3 => self.interp_mode = 3,
                    36 => {
                        self.region_mode = true;
                        self.region_points.clear();
                    }
                    37 => {
                        if self.region_mode && self.region_points.len() >= 3 {
                            let pts = std::mem::take(&mut self.region_points);
                            self.geometry.push_polygon(PolygonShape {
                                points: pts,
                                polarity: self.polarity,
                            });
                        }
                        self.region_mode = false;
                        self.region_points.clear();
                    }
                    70 => self.unit = Unit::Inch,
                    71 => self.unit = Unit::Mm,
                    74 => self.multi_quadrant = false,
                    75 => self.multi_quadrant = true,
                    90 => self.notation = Notation::Absolute,
                    91 => self.notation = Notation::Incremental,
                    _ => {}
                }
            }
            rest = &rest[1 + digits.len()..];
        }

        // アパーチャ選択のみのコマンド (D10*, G54D10*)
        if rest.is_empty() {
            return Ok(());
        }

        // 座標・I/J・Dコードの抽出
        let x_val = match Self::extract_coord_token(rest, 'X', line_no, cmd)? {
            Some(s) => Some(self.convert_coord_axis(&s, false, line_no, cmd, 'X')?),
            None => None,
        };
        let y_val = match Self::extract_coord_token(rest, 'Y', line_no, cmd)? {
            Some(s) => Some(self.convert_coord_axis(&s, true, line_no, cmd, 'Y')?),
            None => None,
        };
        let i_val = match Self::extract_coord_token(rest, 'I', line_no, cmd)? {
            Some(s) => self.convert_coord_axis(&s, false, line_no, cmd, 'I')?,
            None => 0.0,
        };
        let j_val = match Self::extract_coord_token(rest, 'J', line_no, cmd)? {
            Some(s) => self.convert_coord_axis(&s, true, line_no, cmd, 'J')?,
            None => 0.0,
        };

        let d_code = Self::extract_d_code(rest);

        // D10以上はアパーチャ選択
        if let Some(d) = d_code {
            if d >= 10 {
                self.current_aperture = d;
                // 座標が同時に含まれない場合は終了
                if x_val.is_none() && y_val.is_none() {
                    return Ok(());
                }
            } else {
                self.op_mode = d;
            }
        }

        // M02 (終了) など座標がない場合
        if x_val.is_none() && y_val.is_none() && d_code.is_none() {
            return Ok(());
        }

        let (new_x, new_y) = match self.notation {
            Notation::Absolute => (x_val.unwrap_or(self.x), y_val.unwrap_or(self.y)),
            Notation::Incremental => (
                self.x + x_val.unwrap_or(0.0),
                self.y + y_val.unwrap_or(0.0),
            ),
        };

        let op = match d_code {
            Some(d) if d <= 3 => d,
            _ => self.op_mode,
        };

        if self.region_mode {
            match op {
                2 => {
                    // 既存のリージョンが閉じていれば確定して新しいサブリージョン開始
                    if self.region_points.len() >= 3 {
                        let pts = std::mem::take(&mut self.region_points);
                        self.geometry.push_polygon(PolygonShape {
                            points: pts,
                            polarity: self.polarity,
                        });
                    } else {
                        self.region_points.clear();
                    }
                    self.region_points.push(Point2::new(new_x, new_y));
                }
                1 => {
                    if self.region_points.is_empty() {
                        self.region_points.push(Point2::new(self.x, self.y));
                    }
                    if self.interp_mode == 1 {
                        self.region_points.push(Point2::new(new_x, new_y));
                    } else {
                        // リージョン内の円弧を線形補間して追加
                        let center = self.compute_arc_center(self.x, self.y, new_x, new_y, i_val, j_val);
                        let cw = self.interp_mode == 2;
                        let pts = Self::sample_arc_points_with_mode(
                            Point2::new(self.x, self.y),
                            Point2::new(new_x, new_y),
                            center,
                            cw,
                            0.05,
                            self.multi_quadrant,
                        );
                        self.region_points.extend(pts.into_iter().skip(1));
                    }
                }
                _ => {}
            }
        } else {
            match op {
                1 => {
                    let current_ap = self.apertures.get(&self.current_aperture).cloned();
                    let width = current_ap
                        .as_ref()
                        .map(|a| a.stroke_width())
                        .unwrap_or(0.1);
                    if self.interp_mode == 1 {
                        if let Some(ref ap) = current_ap {
                            if self.sweep_aperture_segment(ap, Point2::new(self.x, self.y), Point2::new(new_x, new_y)) {
                                self.x = new_x;
                                self.y = new_y;
                                return Ok(());
                            }
                        }
                        self.geometry.push_segment(Segment {
                            start: Point2::new(self.x, self.y),
                            end: Point2::new(new_x, new_y),
                            width,
                            polarity: self.polarity,
                        });
                    } else {
                        let center = self.compute_arc_center(self.x, self.y, new_x, new_y, i_val, j_val);
                        if let Some(ref ap) = current_ap {
                            if !matches!(ap, Aperture::Circle { .. })
                                && self.sweep_aperture_arc(
                                    ap,
                                    Point2::new(self.x, self.y),
                                    Point2::new(new_x, new_y),
                                    center,
                                    self.interp_mode == 2,
                                )
                            {
                                self.x = new_x;
                                self.y = new_y;
                                return Ok(());
                            }
                        }
                        self.geometry.push_arc(ArcSegment {
                            start: Point2::new(self.x, self.y),
                            end: Point2::new(new_x, new_y),
                            center,
                            clockwise: self.interp_mode == 2,
                            width,
                            polarity: self.polarity,
                        });
                    }
                }
                3 => {
                    self.flash_aperture(Point2::new(new_x, new_y));
                }
                _ => {}
            }
        }

        self.x = new_x;
        self.y = new_y;
        Ok(())
    }

    fn compute_arc_center(
        &self,
        sx: f64,
        sy: f64,
        ex: f64,
        ey: f64,
        i_val: f64,
        j_val: f64,
    ) -> Point2 {
        if self.multi_quadrant {
            Point2::new(sx + i_val, sy + j_val)
        } else {
            // シングルクアドラント: 回転方向に応じた掃引角 <= 90度 条件と半径一致誤差で中心候補を選ぶ
            let clockwise = self.interp_mode == 2;
            let candidates = [
                (sx + i_val.abs(), sy + j_val.abs()),
                (sx - i_val.abs(), sy + j_val.abs()),
                (sx + i_val.abs(), sy - j_val.abs()),
                (sx - i_val.abs(), sy - j_val.abs()),
            ];
            let mut best = candidates[0];
            let mut best_score = f64::INFINITY;
            for (cx, cy) in candidates {
                let r1 = ((sx - cx).powi(2) + (sy - cy).powi(2)).sqrt();
                let r2 = ((ex - cx).powi(2) + (ey - cy).powi(2)).sqrt();
                let r_err = (r1 - r2).abs();
                let sa = (sy - cy).atan2(sx - cx);
                let ea = (ey - cy).atan2(ex - cx);
                let mut sweep = if clockwise { sa - ea } else { ea - sa };
                while sweep < -1e-9 {
                    sweep += 2.0 * PI;
                }
                while sweep >= 2.0 * PI {
                    sweep -= 2.0 * PI;
                }
                let quad_penalty = if sweep <= PI * 0.5 + 1e-3 { 0.0 } else { 1000.0 };
                let score = quad_penalty + r_err;
                if score < best_score {
                    best_score = score;
                    best = (cx, cy);
                }
            }
            Point2::new(best.0, best.1)
        }
    }

    pub fn sample_arc_points(
        start: Point2,
        end: Point2,
        center: Point2,
        clockwise: bool,
        resolution: f64,
    ) -> Vec<Point2> {
        Self::sample_arc_points_with_mode(start, end, center, clockwise, resolution, true)
    }

    pub fn sample_arc_points_with_mode(
        start: Point2,
        end: Point2,
        center: Point2,
        clockwise: bool,
        resolution: f64,
        allow_full_circle: bool,
    ) -> Vec<Point2> {
        let radius = center.distance_to(&start);
        if radius < 1e-6 {
            return vec![start, end];
        }
        if !allow_full_circle && start.distance_to(&end) < 1e-5 {
            return vec![start];
        }
        let start_angle = (start.y - center.y).atan2(start.x - center.x);
        let end_angle = (end.y - center.y).atan2(end.x - center.x);

        let mut sweep = if clockwise {
            let mut s = start_angle - end_angle;
            if s <= 1e-9 {
                s += 2.0 * PI;
            }
            -s
        } else {
            let mut s = end_angle - start_angle;
            if s <= 1e-9 {
                s += 2.0 * PI;
            }
            s
        };

        // 始点と終点がほぼ同じなら全円
        if allow_full_circle && start.distance_to(&end) < 1e-5 {
            sweep = if clockwise { -2.0 * PI } else { 2.0 * PI };
        }

        let arc_len = radius * sweep.abs();
        let steps = ((arc_len / resolution.max(0.01)).ceil() as usize).clamp(8, 256);

        let mut pts = Vec::with_capacity(steps + 1);
        for i in 0..=steps {
            let t = i as f64 / steps as f64;
            let ang = start_angle + sweep * t;
            pts.push(Point2::new(
                center.x + radius * ang.cos(),
                center.y + radius * ang.sin(),
            ));
        }
        pts
    }

    fn flash_aperture(&mut self, pos: Point2) {
        let Some(ap) = self.apertures.get(&self.current_aperture).cloned() else {
            return;
        };
        let pol = self.polarity;

        let mut hole_dia = 0.0;
        match ap {
            Aperture::Circle {
                diameter,
                hole_diameter,
            } => {
                if diameter > 0.0 {
                    self.geometry.push_circle(CircleShape {
                        center: pos,
                        radius: diameter * 0.5,
                        polarity: pol,
                    });
                    hole_dia = hole_diameter;
                }
            }
            Aperture::Rectangle {
                width,
                height,
                hole_diameter,
            } => {
                let hw = width * 0.5;
                let hh = height * 0.5;
                self.geometry.push_polygon(PolygonShape {
                    points: vec![
                        Point2::new(pos.x - hw, pos.y - hh),
                        Point2::new(pos.x + hw, pos.y - hh),
                        Point2::new(pos.x + hw, pos.y + hh),
                        Point2::new(pos.x - hw, pos.y + hh),
                    ],
                    polarity: pol,
                });
                hole_dia = hole_diameter;
            }
            Aperture::Obround {
                width,
                height,
                hole_diameter,
            } => {
                let pts = Self::make_obround_points(pos, width, height);
                self.geometry.push_polygon(PolygonShape {
                    points: pts,
                    polarity: pol,
                });
                hole_dia = hole_diameter;
            }
            Aperture::Polygon {
                outer_diameter,
                vertices,
                rotation_deg,
                hole_diameter,
            } => {
                let pts = Self::make_regular_polygon(pos, outer_diameter * 0.5, vertices, rotation_deg);
                self.geometry.push_polygon(PolygonShape {
                    points: pts,
                    polarity: pol,
                });
                hole_dia = hole_diameter;
            }
            Aperture::Macro { primitives } => {
                for prim in primitives {
                    let effective_pol = match (pol, prim.exposure()) {
                        (Polarity::Dark, true) => Polarity::Dark,
                        (Polarity::Dark, false) => Polarity::Clear,
                        (Polarity::Clear, true) => Polarity::Clear,
                        (Polarity::Clear, false) => Polarity::Dark,
                    };
                    match prim {
                        MacroPrimitive::Circle {
                            diameter,
                            center,
                            rotation_deg,
                            ..
                        } => {
                            let c = Self::rotate_point(center, rotation_deg);
                            self.geometry.push_circle(CircleShape {
                                center: Point2::new(pos.x + c.x, pos.y + c.y),
                                radius: diameter * 0.5,
                                polarity: effective_pol,
                            });
                        }
                        MacroPrimitive::Outline {
                            points,
                            rotation_deg,
                            ..
                        } => {
                            let pts: Vec<Point2> = points
                                .into_iter()
                                .map(|p| {
                                    let rp = Self::rotate_point(p, rotation_deg);
                                    Point2::new(pos.x + rp.x, pos.y + rp.y)
                                })
                                .collect();
                            self.geometry.push_polygon(PolygonShape {
                                points: pts,
                                polarity: effective_pol,
                            });
                        }
                        MacroPrimitive::Polygon {
                            vertices,
                            center,
                            diameter,
                            rotation_deg,
                            ..
                        } => {
                            let c = Self::rotate_point(center, rotation_deg);
                            let pts = Self::make_regular_polygon(
                                Point2::new(pos.x + c.x, pos.y + c.y),
                                diameter * 0.5,
                                vertices,
                                rotation_deg,
                            );
                            self.geometry.push_polygon(PolygonShape {
                                points: pts,
                                polarity: effective_pol,
                            });
                        }
                        MacroPrimitive::VectorLine {
                            width,
                            start,
                            end,
                            rotation_deg,
                            ..
                        } => {
                            let s = Self::rotate_point(start, rotation_deg);
                            let e = Self::rotate_point(end, rotation_deg);
                            self.geometry.push_segment(Segment {
                                start: Point2::new(pos.x + s.x, pos.y + s.y),
                                end: Point2::new(pos.x + e.x, pos.y + e.y),
                                width,
                                polarity: effective_pol,
                            });
                        }
                        MacroPrimitive::CenterLine {
                            width,
                            height,
                            center,
                            rotation_deg,
                            ..
                        } => {
                            let hw = width * 0.5;
                            let hh = height * 0.5;
                            let local = [
                                Point2::new(center.x - hw, center.y - hh),
                                Point2::new(center.x + hw, center.y - hh),
                                Point2::new(center.x + hw, center.y + hh),
                                Point2::new(center.x - hw, center.y + hh),
                            ];
                            let pts = local
                                .into_iter()
                                .map(|p| {
                                    let rp = Self::rotate_point(p, rotation_deg);
                                    Point2::new(pos.x + rp.x, pos.y + rp.y)
                                })
                                .collect();
                            self.geometry.push_polygon(PolygonShape {
                                points: pts,
                                polarity: effective_pol,
                            });
                        }
                    }
                }
            }
        }

        if pol == Polarity::Dark && hole_dia > 1e-6 {
            self.geometry.push_circle(CircleShape {
                center: pos,
                radius: hole_dia * 0.5,
                polarity: Polarity::Clear,
            });
        }
    }

    fn aperture_local_polygons(ap: &Aperture) -> Option<Vec<Vec<Point2>>> {
        let origin = Point2::new(0.0, 0.0);
        match ap {
            Aperture::Circle { .. } => None,
            Aperture::Rectangle { width, height, .. } => {
                if *width <= 1e-6 || *height <= 1e-6 {
                    return None;
                }
                let hw = width * 0.5;
                let hh = height * 0.5;
                Some(vec![vec![
                    Point2::new(-hw, -hh),
                    Point2::new(hw, -hh),
                    Point2::new(hw, hh),
                    Point2::new(-hw, hh),
                ]])
            }
            Aperture::Obround { width, height, .. } => {
                if *width <= 1e-6 || *height <= 1e-6 {
                    return None;
                }
                Some(vec![Self::make_obround_points(origin, *width, *height)])
            }
            Aperture::Polygon {
                outer_diameter,
                vertices,
                rotation_deg,
                ..
            } => {
                if *outer_diameter <= 1e-6 || *vertices < 3 {
                    return None;
                }
                Some(vec![Self::make_regular_polygon(
                    origin,
                    outer_diameter * 0.5,
                    *vertices,
                    *rotation_deg,
                )])
            }
            Aperture::Macro { primitives } => {
                let mut polys = Vec::new();
                for prim in primitives {
                    if !prim.exposure() {
                        continue;
                    }
                    match prim {
                        MacroPrimitive::Circle {
                            diameter,
                            center,
                            rotation_deg,
                            ..
                        } if *diameter > 1e-6 => {
                            let c = Self::rotate_point(*center, *rotation_deg);
                            polys.push(Self::make_regular_polygon(c, diameter * 0.5, 16, 0.0));
                        }
                        MacroPrimitive::Polygon {
                            vertices,
                            center,
                            diameter,
                            rotation_deg,
                            ..
                        } if *diameter > 1e-6 && *vertices >= 3 => {
                            let c = Self::rotate_point(*center, *rotation_deg);
                            polys.push(Self::make_regular_polygon(
                                c,
                                diameter * 0.5,
                                *vertices,
                                *rotation_deg,
                            ));
                        }
                        MacroPrimitive::CenterLine {
                            width,
                            height,
                            center,
                            rotation_deg,
                            ..
                        } if *width > 1e-6 && *height > 1e-6 => {
                            let hw = width * 0.5;
                            let hh = height * 0.5;
                            let pts = [
                                Point2::new(center.x - hw, center.y - hh),
                                Point2::new(center.x + hw, center.y - hh),
                                Point2::new(center.x + hw, center.y + hh),
                                Point2::new(center.x - hw, center.y + hh),
                            ]
                            .into_iter()
                            .map(|p| Self::rotate_point(p, *rotation_deg))
                            .collect();
                            polys.push(pts);
                        }
                        MacroPrimitive::VectorLine {
                            width,
                            start,
                            end,
                            rotation_deg,
                            ..
                        } if *width > 1e-6 => {
                            let dx = end.x - start.x;
                            let dy = end.y - start.y;
                            let len = (dx * dx + dy * dy).sqrt();
                            if len > 1e-6 {
                                let nx = -dy / len * (width * 0.5);
                                let ny = dx / len * (width * 0.5);
                                let pts = [
                                    Point2::new(start.x + nx, start.y + ny),
                                    Point2::new(end.x + nx, end.y + ny),
                                    Point2::new(end.x - nx, end.y - ny),
                                    Point2::new(start.x - nx, start.y - ny),
                                ]
                                .into_iter()
                                .map(|p| Self::rotate_point(p, *rotation_deg))
                                .collect();
                                polys.push(pts);
                            }
                        }
                        MacroPrimitive::Outline {
                            points,
                            rotation_deg,
                            ..
                        } if points.len() >= 3 => {
                            let pts = points
                                .iter()
                                .map(|p| Self::rotate_point(*p, *rotation_deg))
                                .collect();
                            polys.push(pts);
                        }
                        _ => {}
                    }
                }
                if polys.is_empty() {
                    None
                } else {
                    Some(polys)
                }
            }
        }
    }

    fn sweep_aperture_segment(&mut self, ap: &Aperture, p1: Point2, p2: Point2) -> bool {
        let Some(local_polys) = Self::aperture_local_polygons(ap) else {
            return false;
        };
        let mut pushed = false;
        for poly in local_polys {
            let mut sweep_pts = Vec::with_capacity(poly.len() * 2);
            for pt in &poly {
                sweep_pts.push(Point2::new(p1.x + pt.x, p1.y + pt.y));
                sweep_pts.push(Point2::new(p2.x + pt.x, p2.y + pt.y));
            }
            let hull = Self::convex_hull(&sweep_pts);
            if hull.len() >= 3 {
                self.geometry.push_polygon(PolygonShape {
                    points: hull,
                    polarity: self.polarity,
                });
                pushed = true;
            }
        }
        pushed
    }

    fn sweep_aperture_arc(
        &mut self,
        ap: &Aperture,
        start: Point2,
        end: Point2,
        center: Point2,
        clockwise: bool,
    ) -> bool {
        let r = center.distance_to(&start);
        if r <= 1e-6 {
            return false;
        }
        let a_start = (start.y - center.y).atan2(start.x - center.x);
        let a_end = (end.y - center.y).atan2(end.x - center.x);
        let mut delta = a_end - a_start;
        if clockwise {
            if delta >= 0.0 {
                delta -= 2.0 * PI;
            }
            if delta.abs() < 1e-6 && start.distance_to(&end) < 1e-4 {
                delta = -2.0 * PI;
            }
        } else {
            if delta <= 0.0 {
                delta += 2.0 * PI;
            }
            if delta.abs() < 1e-6 && start.distance_to(&end) < 1e-4 {
                delta = 2.0 * PI;
            }
        }

        let steps = ((delta.abs() * 18.0 / PI).ceil() as usize).clamp(4, 72);
        let mut prev = start;
        let mut pushed = false;
        for i in 1..=steps {
            let t = (i as f64) / (steps as f64);
            let ang = a_start + delta * t;
            let next = if i == steps {
                end
            } else {
                Point2::new(center.x + r * ang.cos(), center.y + r * ang.sin())
            };
            if self.sweep_aperture_segment(ap, prev, next) {
                pushed = true;
            }
            prev = next;
        }
        pushed
    }

    fn rotate_point(p: Point2, deg: f64) -> Point2 {
        if deg.abs() < 1e-9 {
            return p;
        }
        let rad = deg.to_radians();
        let (s, c) = rad.sin_cos();
        Point2::new(p.x * c - p.y * s, p.x * s + p.y * c)
    }

    fn make_regular_polygon(center: Point2, radius: f64, vertices: usize, rot_deg: f64) -> Vec<Point2> {
        let mut pts = Vec::with_capacity(vertices);
        let rot_rad = rot_deg.to_radians();
        for i in 0..vertices {
            let ang = rot_rad + 2.0 * PI * (i as f64) / (vertices as f64);
            pts.push(Point2::new(
                center.x + radius * ang.cos(),
                center.y + radius * ang.sin(),
            ));
        }
        pts
    }

    fn make_obround_points(center: Point2, width: f64, height: f64) -> Vec<Point2> {
        let mut pts = Vec::new();
        let steps = 12;
        if width >= height {
            let r = height * 0.5;
            let dx = (width - height) * 0.5;
            for i in 0..=steps {
                let ang = -PI * 0.5 + PI * (i as f64) / (steps as f64);
                pts.push(Point2::new(center.x + dx + r * ang.cos(), center.y + r * ang.sin()));
            }
            for i in 0..=steps {
                let ang = PI * 0.5 + PI * (i as f64) / (steps as f64);
                pts.push(Point2::new(center.x - dx + r * ang.cos(), center.y + r * ang.sin()));
            }
        } else {
            let r = width * 0.5;
            let dy = (height - width) * 0.5;
            for i in 0..=steps {
                let ang = 0.0 + PI * (i as f64) / (steps as f64);
                pts.push(Point2::new(center.x + r * ang.cos(), center.y + dy + r * ang.sin()));
            }
            for i in 0..=steps {
                let ang = PI + PI * (i as f64) / (steps as f64);
                pts.push(Point2::new(center.x + r * ang.cos(), center.y - dy + r * ang.sin()));
            }
        }
        pts
    }

    fn extract_coord_token(
        s: &str,
        axis: char,
        line_no: usize,
        full_cmd: &str,
    ) -> Result<Option<String>, String> {
        let bytes = s.as_bytes();
        let target = axis as u8;
        for i in 0..bytes.len() {
            if bytes[i] == target {
                let mut end = i + 1;
                while end < bytes.len() {
                    let b = bytes[end];
                    if matches!(b, b'X' | b'Y' | b'I' | b'J' | b'D' | b'G' | b'M') {
                        break;
                    }
                    end += 1;
                }
                let tok = s[i + 1..end].trim();
                let digits = tok
                    .strip_prefix('+')
                    .or_else(|| tok.strip_prefix('-'))
                    .unwrap_or(tok);
                if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
                    return Err(format!(
                        "Gerber {} 行目 ({}): {} 座標の数値が不正です: {}",
                        line_no, full_cmd, axis, tok
                    ));
                }
                return Ok(Some(tok.to_string()));
            }
        }
        Ok(None)
    }

    fn extract_d_code(s: &str) -> Option<i32> {
        let pos = s.rfind('D')?;
        let digits: String = s[pos + 1..]
            .chars()
            .take_while(|c| c.is_ascii_digit())
            .collect();
        if digits.is_empty() {
            None
        } else {
            digits.parse::<i32>().ok()
        }
    }

    fn convert_coord_axis(
        &self,
        raw: &str,
        is_y: bool,
        line_no: usize,
        full_cmd: &str,
        axis: char,
    ) -> Result<f64, String> {
        let (sign, digits) = if let Some(rest) = raw.strip_prefix('-') {
            (-1.0, rest)
        } else if let Some(rest) = raw.strip_prefix('+') {
            (1.0, rest)
        } else {
            (1.0, raw)
        };

        let (fmt_int, fmt_dec) = if is_y {
            (self.fmt_y_int, self.fmt_y_dec)
        } else {
            (self.fmt_x_int, self.fmt_x_dec)
        };
        let total = fmt_int + fmt_dec;
        let padded = match self.zero_suppression {
            ZeroSuppression::Leading => {
                if digits.len() < total {
                    format!("{:0>width$}", digits, width = total)
                } else {
                    digits.to_string()
                }
            }
            ZeroSuppression::Trailing => {
                if digits.len() < total {
                    format!("{:0<width$}", digits, width = total)
                } else {
                    digits.to_string()
                }
            }
        };

        let split_pos = padded.len().saturating_sub(fmt_dec);
        let int_part = &padded[..split_pos];
        let dec_part = &padded[split_pos..];
        let num_str = format!("{}.{}", if int_part.is_empty() { "0" } else { int_part }, dec_part);
        let parsed = num_str.parse::<f64>().map_err(|_| {
            format!(
                "Gerber {} 行目 ({}): {} 座標の変換に失敗しました: {}",
                line_no, full_cmd, axis, raw
            )
        })?;
        let val = parsed * sign * self.unit_scale();
        if !val.is_finite() {
            return Err(format!(
                "Gerber {} 行目 ({}): {} 座標が非有限値です: {}",
                line_no, full_cmd, axis, raw
            ));
        }
        Ok(val)
    }
}

impl MacroPrimitive {
    fn exposure(&self) -> bool {
        match self {
            MacroPrimitive::Circle { exposure, .. }
            | MacroPrimitive::Outline { exposure, .. }
            | MacroPrimitive::Polygon { exposure, .. }
            | MacroPrimitive::VectorLine { exposure, .. }
            | MacroPrimitive::CenterLine { exposure, .. } => *exposure,
        }
    }
}
