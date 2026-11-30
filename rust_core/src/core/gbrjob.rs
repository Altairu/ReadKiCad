//! KiCad 製造ジョブファイル (.gbrjob) の軽量パーサー

use std::fs;
use std::path::Path;

#[derive(Debug, Clone, Default, PartialEq)]
pub struct GbrJobInfo {
    pub copper_top: Option<String>,
    pub copper_bottom: Option<String>,
    pub profile: Option<String>,
    pub board_thickness_mm: Option<f64>,
}

/// JSON 文字列から `"key": "value"` の文字列値を抽出する
fn extract_json_string(src: &str, key: &str) -> Option<String> {
    let pattern = format!("\"{}\"", key);
    let idx = src.find(&pattern)?;
    let after_key = &src[idx + pattern.len()..];
    let colon = after_key.find(':')?;
    let rest = after_key[colon + 1..].trim_start();
    let rest = rest.strip_prefix('"')?;
    let mut out = String::new();
    let mut escaped = false;
    for ch in rest.chars() {
        if escaped {
            out.push(ch);
            escaped = false;
        } else if ch == '\\' {
            escaped = true;
        } else if ch == '"' {
            return Some(out);
        } else {
            out.push(ch);
        }
    }
    None
}

/// JSON 文字列から `"key": number` の数値を抽出する
fn extract_json_number(src: &str, key: &str) -> Option<f64> {
    let pattern = format!("\"{}\"", key);
    let idx = src.find(&pattern)?;
    let after_key = &src[idx + pattern.len()..];
    let colon = after_key.find(':')?;
    let rest = after_key[colon + 1..].trim_start();
    let num_str: String = rest
        .chars()
        .take_while(|c| c.is_ascii_digit() || matches!(c, '.' | '-' | '+' | 'e' | 'E'))
        .collect();
    let v = num_str.parse::<f64>().ok()?;
    if v.is_finite() {
        Some(v)
    } else {
        None
    }
}

/// `.gbrjob` の JSON テキストを解析して対象ファイルと基板厚を抽出する
pub fn parse_gbrjob_str(content: &str) -> Result<GbrJobInfo, String> {
    if !content.trim_start().starts_with('{') {
        return Err(".gbrjob ファイルの JSON 形式が不正です。".to_string());
    }

    let mut info = GbrJobInfo::default();
    if let Some(thickness) = extract_json_number(content, "BoardThickness") {
        if thickness > 0.0 {
            info.board_thickness_mm = Some(thickness);
        }
    }

    if let Some(fa_idx) = content.find("\"FilesAttributes\"") {
        let slice = &content[fa_idx..];
        let mut depth = 0i32;
        let mut obj_start = None;
        for (i, ch) in slice.char_indices() {
            match ch {
                '{' => {
                    if depth == 0 {
                        obj_start = Some(i);
                    }
                    depth += 1;
                }
                '}' => {
                    depth -= 1;
                    if depth == 0 {
                        if let Some(start) = obj_start {
                            let obj = &slice[start..=i];
                            let path = extract_json_string(obj, "Path");
                            let func = extract_json_string(obj, "FileFunction");
                            if let (Some(p), Some(f)) = (path, func) {
                                let fl = f.to_lowercase();
                                if fl.starts_with("profile") && info.profile.is_none() {
                                    info.profile = Some(p);
                                } else if fl.starts_with("copper") {
                                    if fl.ends_with(",top") && info.copper_top.is_none() {
                                        info.copper_top = Some(p);
                                    } else if (fl.ends_with(",bot") || fl.ends_with(",bottom"))
                                        && info.copper_bottom.is_none()
                                    {
                                        info.copper_bottom = Some(p);
                                    }
                                }
                            }
                        }
                        obj_start = None;
                    }
                }
                ']' if depth == 0 => break,
                _ => {}
            }
        }
    }

    Ok(info)
}

/// `.gbrjob` ファイルを読み込んで解析する
pub fn parse_gbrjob_file<P: AsRef<Path>>(path: P) -> Result<GbrJobInfo, String> {
    let bytes = fs::read(path.as_ref())
        .map_err(|e| format!(".gbrjob ファイルの読み込みに失敗しました: {}", e))?;
    let content = String::from_utf8_lossy(&bytes);
    parse_gbrjob_str(&content)
}
