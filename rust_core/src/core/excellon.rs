//! Excellon ドリルファイルパーサー

use std::collections::HashMap;
use std::fs;
use std::path::Path;

use crate::core::geometry::{DrillData, DrillHole, DrillSlot, Point2};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Unit {
    Mm,
    Inch,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ZeroMode {
    Leading,  // LZ: 先頭ゼロを残す（末尾ゼロ省略）
    Trailing, // TZ: 末尾ゼロを残す（先頭ゼロ省略）
}

pub struct ExcellonParser {
    drill_data: DrillData,
    tools: HashMap<i32, f64>,
    current_tool: Option<i32>,
    current_x: f64,
    current_y: f64,
    unit: Unit,
    zero_mode: ZeroMode,
    fmt_int: usize,
    fmt_dec: usize,
    has_explicit_format: bool,
    in_header: bool,
    incremental: bool,
    routing_mode: bool,
    tool_down: bool,
}

impl ExcellonParser {
    pub fn new() -> Self {
        Self {
            drill_data: DrillData::new(),
            tools: HashMap::new(),
            current_tool: None,
            current_x: 0.0,
            current_y: 0.0,
            unit: Unit::Mm,
            zero_mode: ZeroMode::Trailing,
            fmt_int: 3,
            fmt_dec: 3,
            has_explicit_format: false,
            in_header: false,
            incremental: false,
            routing_mode: false,
            tool_down: false,
        }
    }

    pub fn parse_file<P: AsRef<Path>>(path: P) -> Result<DrillData, String> {
        let bytes = fs::read(path.as_ref())
            .map_err(|e| format!("ドリルファイルの読み込みに失敗しました: {}", e))?;
        let content = String::from_utf8_lossy(&bytes);
        let mut parser = Self::new();
        Ok(parser.parse(&content))
    }

    pub fn parse(&mut self, content: &str) -> DrillData {
        for raw_line in content.lines() {
            let line = raw_line.trim();
            if line.is_empty() {
                continue;
            }

            // コメント内のフォーマットヒントをチェック (; FILE_FORMAT=3:3 など)
            if line.starts_with(';') {
                self.check_comment_hints(line);
                continue;
            }

            if line == "M48" {
                self.in_header = true;
                continue;
            }
            if line == "%" || line == "M95" {
                self.in_header = false;
                continue;
            }
            if line == "M30" {
                break;
            }

            if line.starts_with("METRIC") || line == "M71" {
                self.unit = Unit::Mm;
                if !self.has_explicit_format {
                    self.fmt_int = 3;
                    self.fmt_dec = 3;
                }
                if line.contains("TZ") {
                    self.zero_mode = ZeroMode::Trailing;
                } else if line.contains("LZ") {
                    self.zero_mode = ZeroMode::Leading;
                }
                continue;
            }
            if line.starts_with("INCH") || line == "M72" {
                self.unit = Unit::Inch;
                if !self.has_explicit_format {
                    self.fmt_int = 2;
                    self.fmt_dec = 4;
                }
                if line.contains("TZ") {
                    self.zero_mode = ZeroMode::Trailing;
                } else if line.contains("LZ") {
                    self.zero_mode = ZeroMode::Leading;
                }
                continue;
            }

            if line == "G90" || line == "ICI,OFF" {
                self.incremental = false;
                continue;
            }
            if line == "G91" || line == "ICI,ON" {
                self.incremental = true;
                continue;
            }
            if line == "G05" {
                self.routing_mode = false;
                self.tool_down = false;
                continue;
            }
            if line == "M15" {
                self.tool_down = true;
                continue;
            }
            if line == "M16" {
                self.tool_down = false;
                continue;
            }
            if line.starts_with("FMAT") {
                continue;
            }

            // ツール定義 (例: T01C0.800, T1F...S...C0.8)
            if line.starts_with('T') {
                if line.contains('C') {
                    self.parse_tool_definition(line);
                } else {
                    self.parse_tool_selection(line);
                }
                continue;
            }

            // 長穴 (G85)
            if let Some(g85_pos) = line.find("G85") {
                self.parse_slot(&line[..g85_pos], &line[g85_pos + 3..]);
                continue;
            }

            // ルーティング位置決め (G00)
            if let Some(rest) = line.strip_prefix("G00") {
                self.routing_mode = true;
                self.update_position_only(rest);
                continue;
            }

            // ルーティング直線補間 (G01)
            if let Some(rest) = line.strip_prefix("G01") {
                self.routing_mode = true;
                self.parse_route_segment(rest);
                continue;
            }

            // 通常座標またはルーティング継続座標
            if line.starts_with('X') || line.starts_with('Y') {
                if self.routing_mode {
                    self.parse_route_segment(line);
                } else {
                    self.parse_coordinate(line);
                }
            }
        }

        std::mem::take(&mut self.drill_data)
    }

    fn check_comment_hints(&mut self, line: &str) {
        if let Some(pos) = line.find("FILE_FORMAT=") {
            let rest = &line[pos + "FILE_FORMAT=".len()..];
            let parts: Vec<&str> = rest.split(':').collect();
            if parts.len() == 2 {
                if let (Ok(i), Ok(d)) = (
                    parts[0].trim().parse::<usize>(),
                    parts[1].trim().parse::<usize>(),
                ) {
                    self.fmt_int = i;
                    self.fmt_dec = d;
                    self.has_explicit_format = true;
                }
            }
        }
    }

    fn parse_tool_definition(&mut self, line: &str) {
        let digits: String = line[1..].chars().take_while(|c| c.is_ascii_digit()).collect();
        let Ok(tool_num) = digits.parse::<i32>() else {
            return;
        };
        if let Some(c_pos) = line.find('C') {
            let dia_str: String = line[c_pos + 1..]
                .chars()
                .take_while(|c| c.is_ascii_digit() || *c == '.')
                .collect();
            if let Ok(mut dia) = dia_str.parse::<f64>() {
                if self.unit == Unit::Inch {
                    dia *= 25.4;
                }
                self.tools.insert(tool_num, dia);
                if !self.in_header && tool_num != 0 {
                    self.current_tool = Some(tool_num);
                }
            }
        }
    }

    fn parse_tool_selection(&mut self, line: &str) {
        let digits: String = line[1..].chars().take_while(|c| c.is_ascii_digit()).collect();
        if let Ok(tool_num) = digits.parse::<i32>() {
            if tool_num == 0 {
                self.current_tool = None;
            } else {
                self.current_tool = Some(tool_num);
            }
        }
    }

    fn extract_axis(s: &str, axis: char) -> Option<String> {
        let idx = s.find(axis)?;
        let val: String = s[idx + 1..]
            .chars()
            .take_while(|c| c.is_ascii_digit() || *c == '.' || *c == '+' || *c == '-')
            .collect();
        if val.is_empty() {
            None
        } else {
            Some(val)
        }
    }

    fn resolve_axis(&self, raw_part: &str, axis: char, current: f64) -> f64 {
        match Self::extract_axis(raw_part, axis) {
            Some(s) => {
                let v = self.convert_coord(&s);
                if self.incremental {
                    current + v
                } else {
                    v
                }
            }
            None => current,
        }
    }

    fn update_position_only(&mut self, line: &str) {
        self.current_x = self.resolve_axis(line, 'X', self.current_x);
        self.current_y = self.resolve_axis(line, 'Y', self.current_y);
    }

    fn parse_route_segment(&mut self, line: &str) {
        let sx = self.current_x;
        let sy = self.current_y;
        let ex = self.resolve_axis(line, 'X', sx);
        let ey = self.resolve_axis(line, 'Y', sy);
        self.current_x = ex;
        self.current_y = ey;

        if self.tool_down {
            if let Some(t) = self.current_tool {
                if let Some(&dia) = self.tools.get(&t) {
                    self.drill_data.slots.push(DrillSlot {
                        start: Point2::new(sx, sy),
                        end: Point2::new(ex, ey),
                        diameter: dia,
                    });
                }
            }
        }
    }

    fn parse_coordinate(&mut self, line: &str) {
        self.current_x = self.resolve_axis(line, 'X', self.current_x);
        self.current_y = self.resolve_axis(line, 'Y', self.current_y);

        if let Some(t) = self.current_tool {
            if let Some(&dia) = self.tools.get(&t) {
                self.drill_data.holes.push(DrillHole {
                    position: Point2::new(self.current_x, self.current_y),
                    diameter: dia,
                });
            }
        }
    }

    fn parse_slot(&mut self, start_part: &str, end_part: &str) {
        let sx = self.resolve_axis(start_part, 'X', self.current_x);
        let sy = self.resolve_axis(start_part, 'Y', self.current_y);

        let ex = self.resolve_axis(end_part, 'X', sx);
        let ey = self.resolve_axis(end_part, 'Y', sy);

        self.current_x = ex;
        self.current_y = ey;

        if let Some(t) = self.current_tool {
            if let Some(&dia) = self.tools.get(&t) {
                self.drill_data.slots.push(DrillSlot {
                    start: Point2::new(sx, sy),
                    end: Point2::new(ex, ey),
                    diameter: dia,
                });
            }
        }
    }

    fn convert_coord(&self, raw: &str) -> f64 {
        let mut val = if raw.contains('.') {
            raw.parse::<f64>().unwrap_or(0.0)
        } else {
            let (sign, digits) = if let Some(r) = raw.strip_prefix('-') {
                (-1.0, r)
            } else if let Some(r) = raw.strip_prefix('+') {
                (1.0, r)
            } else {
                (1.0, raw)
            };
            let total = self.fmt_int + self.fmt_dec;
            let padded = match self.zero_mode {
                // TZ (Trailing Zeroes kept): 先頭ゼロが省略されているため左側を 0 埋めする
                ZeroMode::Trailing => format!("{:0>width$}", digits, width = total),
                // LZ (Leading Zeroes kept): 末尾ゼロが省略されているため右側を 0 埋めする
                ZeroMode::Leading => format!("{:0<width$}", digits, width = total),
            };
            let split_pos = padded.len().saturating_sub(self.fmt_dec);
            let int_part = &padded[..split_pos];
            let dec_part = &padded[split_pos..];
            let num = format!("{}.{}", if int_part.is_empty() { "0" } else { int_part }, dec_part);
            sign * num.parse::<f64>().unwrap_or(0.0)
        };

        if self.unit == Unit::Inch {
            val *= 25.4;
        }
        val
    }
}
