//! NCVC 切削条件ファイル (.nci) およびレイヤ割り当てファイル (.ncl) の生成モジュール

use std::fs;
use std::path::Path;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct RkCuttingParams {
    pub copper_spindle: i32,
    pub copper_feed: f64,
    pub copper_zfeed: f64,
    pub copper_r: f64,
    pub copper_zcut: f64,
    pub edge_spindle: i32,
    pub edge_feed: f64,
    pub edge_zfeed: f64,
    pub edge_r: f64,
    pub edge_deep_final: f64,
    pub edge_zstep: f64,
    pub drill_spindle: i32,
    pub drill_feed: f64,
    pub drill_r: f64,
    pub drill_z: f64,
    pub drill_circle: i32,
}

impl Default for RkCuttingParams {
    fn default() -> Self {
        Self {
            copper_spindle: 10000,
            copper_feed: 100.0,
            copper_zfeed: 50.0,
            copper_r: 2.0,
            copper_zcut: -0.06,
            edge_spindle: 10000,
            edge_feed: 80.0,
            edge_zfeed: 40.0,
            edge_r: 2.0,
            edge_deep_final: -1.7,
            edge_zstep: -0.4,
            drill_spindle: 10000,
            drill_feed: 60.0,
            drill_r: 2.0,
            drill_z: -2.0,
            drill_circle: 1,
        }
    }
}

pub fn render_copper_nci(p: &RkCuttingParams) -> String {
    format!(
        "##\r\n\
## NCVC: Copper Isolation / Trace Cutting Template (ReadKiCad)\r\n\
##\r\n\
#--> Page:1\r\n\
Spindle             = {:>8}     ; Spindle RPM\r\n\
Feed                = {:>10.3} ; Feed Rate (mm/min)\r\n\
ZFeed               = {:>10.3} ; Z Plunge Rate (mm/min)\r\n\
ZG0Stop             = {:>10.3} ; R-Point (mm)\r\n\
ZCut                = {:>10.3} ; Cut Depth (mm)\r\n\
G92X                =      0.000 ; G92 X\r\n\
G92Y                =      0.000 ; G92 Y\r\n\
G92Z                =     10.000 ; G92 Z\r\n\
#--> Page:2\r\n\
XRev                =        0\r\n\
YRev                =        0\r\n\
LineAdd             =        0\r\n\
LineForm            = \"N%04d\"\r\n\
LineAddType         =        1\r\n\
EOB                 = \"\"\r\n\
G90                 =        0\r\n\
ZReturn             =        1\r\n\
GClip               =        1\r\n\
DisableSpindle      =        0\r\n\
#--> Page:3\r\n\
Dot                 =        0\r\n\
FDot                =        0\r\n\
ZeroCut             =        1\r\n\
CircleCode          =        1\r\n\
CircleIJ            =        1\r\n\
CircleHalf          =        0\r\n\
Ellipse             =        0.500\r\n\
EllipseFlg          =        1\r\n\
#--> Page:4\r\n\
Deep                =        0\r\n\
#--> Page:6\r\n\
LayerComment        =        1\r\n\
#--> Page:7\r\n\
Tolerance           =        0.001\r\n\
ToleranceProcess    =        0\r\n",
        p.copper_spindle, p.copper_feed, p.copper_zfeed, p.copper_r, p.copper_zcut
    )
}

pub fn render_edge_nci(p: &RkCuttingParams) -> String {
    let first_cut = if p.edge_zstep > p.edge_deep_final {
        p.edge_zstep
    } else {
        p.edge_deep_final
    };
    format!(
        "##\r\n\
## NCVC: Board Edge / Slot Multi-Pass Cutting Template (ReadKiCad)\r\n\
##\r\n\
#--> Page:1\r\n\
Spindle             = {:>8}     ; Spindle RPM\r\n\
Feed                = {:>10.3} ; Feed Rate (mm/min)\r\n\
ZFeed               = {:>10.3} ; Z Plunge Rate (mm/min)\r\n\
ZG0Stop             = {:>10.3} ; R-Point (mm)\r\n\
ZCut                = {:>10.3} ; First Pass Depth (mm)\r\n\
G92X                =      0.000 ; G92 X\r\n\
G92Y                =      0.000 ; G92 Y\r\n\
G92Z                =     10.000 ; G92 Z\r\n\
#--> Page:2\r\n\
XRev                =        0\r\n\
YRev                =        0\r\n\
LineAdd             =        0\r\n\
LineForm            = \"N%04d\"\r\n\
LineAddType         =        1\r\n\
EOB                 = \"\"\r\n\
G90                 =        0\r\n\
ZReturn             =        1\r\n\
GClip               =        1\r\n\
DisableSpindle      =        0\r\n\
#--> Page:3\r\n\
Dot                 =        0\r\n\
FDot                =        0\r\n\
ZeroCut             =        1\r\n\
CircleCode          =        1\r\n\
CircleIJ            =        1\r\n\
CircleHalf          =        0\r\n\
Ellipse             =        0.500\r\n\
EllipseFlg          =        1\r\n\
#--> Page:4\r\n\
Deep                =        1     ; Multi-pass Z cutting\r\n\
DeepFinal           = {:>10.3} ; Final Z Depth (mm)\r\n\
ZStep               = {:>10.3} ; Z Step per Pass (mm)\r\n\
DeepAProcess        =        0\r\n\
DeepCProcess        =        1\r\n\
DeepZProcess        =        1\r\n\
DeepFinishSet       =        0\r\n\
#--> Page:6\r\n\
LayerComment        =        1\r\n\
#--> Page:7\r\n\
Tolerance           =        0.001\r\n\
ToleranceProcess    =        0\r\n",
        p.edge_spindle,
        p.edge_feed,
        p.edge_zfeed,
        p.edge_r,
        first_cut,
        p.edge_deep_final,
        p.edge_zstep
    )
}

pub fn render_drill_nci(p: &RkCuttingParams) -> String {
    let drill_circle_flag = if p.drill_circle != 0 { 1 } else { 0 };
    format!(
        "##\r\n\
## NCVC: PCB Drilling Template (ReadKiCad)\r\n\
##\r\n\
#--> Page:1\r\n\
Spindle             = {:>8}     ; Spindle RPM\r\n\
Feed                = {:>10.3} ; Feed Rate (mm/min)\r\n\
ZFeed               = {:>10.3} ; Z Plunge Rate (mm/min)\r\n\
ZG0Stop             = {:>10.3} ; R-Point (mm)\r\n\
ZCut                = {:>10.3} ; Cut Depth (mm)\r\n\
G92X                =      0.000 ; G92 X\r\n\
G92Y                =      0.000 ; G92 Y\r\n\
G92Z                =     10.000 ; G92 Z\r\n\
#--> Page:2\r\n\
XRev                =        0\r\n\
YRev                =        0\r\n\
LineAdd             =        0\r\n\
LineForm            = \"N%04d\"\r\n\
LineAddType         =        1\r\n\
EOB                 = \"\"\r\n\
G90                 =        0\r\n\
ZReturn             =        1\r\n\
GClip               =        1\r\n\
DisableSpindle      =        0\r\n\
#--> Page:5\r\n\
DrillSpindle        = {:>8}     ; Drill Spindle RPM\r\n\
DrillFeed           = {:>10.3} ; Drill Z Feed (mm/min)\r\n\
DrillR              = {:>10.3} ; Drill R-Point (mm)\r\n\
DrillZ              = {:>10.3} ; Drill Depth (mm)\r\n\
DrillMatch          =        1     ; Ignore duplicate coordinates\r\n\
Dwell               =        0\r\n\
DwellFormat         =        0\r\n\
DrillProcess        =        2     ; Drill only\r\n\
DrillZProcess       =        0     ; G81/G82\r\n\
DrillCircle         = {:>8}     ; Treat circles as drill holes\r\n\
DrillCircleR        =        5.000 ; Max radius (mm)\r\n\
DrillSort           =        0     ; Ascending\r\n\
DrillBreak          =        1     ; Insert comment per hole size\r\n\
DrillCircleProcess  =        1\r\n\
#--> Page:6\r\n\
LayerComment        =        1\r\n",
        p.drill_spindle,
        p.drill_feed,
        p.drill_feed,
        p.drill_r,
        p.drill_z,
        p.drill_spindle,
        p.drill_feed,
        p.drill_r,
        p.drill_z,
        drill_circle_flag
    )
}

fn sanitize_prefix(prefix: &str) -> String {
    let trimmed = prefix.trim();
    if trimmed.is_empty() {
        return String::new();
    }
    let mut s: String = trimmed
        .chars()
        .map(|c| match c {
            '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*' => '_',
            _ if c.is_control() => '_',
            _ => c,
        })
        .collect();
    while s.ends_with('_') || s.ends_with('.') || s.ends_with(' ') {
        s.pop();
    }
    s
}

fn parse_diameter_suffix(layer: &str, prefix: &str) -> f64 {
    layer
        .strip_prefix(prefix)
        .and_then(|s| s.parse::<f64>().ok())
        .unwrap_or(f64::INFINITY)
}

fn layer_sort_key(layer: &str) -> (u8, f64) {
    if layer == "Edge_Cuts" {
        (3, 0.0)
    } else if layer == "Mill_Hole" {
        (2, f64::INFINITY)
    } else if layer.starts_with("Slot_") {
        (2, parse_diameter_suffix(layer, "Slot_D"))
    } else if layer.starts_with("Drill_") {
        (1, parse_diameter_suffix(layer, "Drill_D"))
    } else {
        (0, 0.0)
    }
}

/// レイヤ一覧を重複除去し、基板切削順（銅箔 -> ドリル -> 長穴 -> 外形）へ並べ替える
pub fn sort_and_dedup_layers(layers: &[String]) -> Vec<String> {
    let mut unique: Vec<String> = Vec::with_capacity(layers.len());
    for l in layers {
        if !l.is_empty() && !unique.contains(l) {
            unique.push(l.clone());
        }
    }
    unique.sort_by(|a, b| {
        let (ka, da) = layer_sort_key(a);
        let (kb, db) = layer_sort_key(b);
        ka.cmp(&kb)
            .then_with(|| da.partial_cmp(&db).unwrap_or(std::cmp::Ordering::Equal))
    });
    unique
}

pub fn render_layers_ncl_with_prefix(
    layers: &[String],
    params: &RkCuttingParams,
    file_prefix: &str,
) -> String {
    let default_layers = [
        "B_Cu_Iso",
        "B_Cu",
        "F_Cu_Iso",
        "F_Cu",
        "Drill_D0.80",
        "Drill_D1.00",
        "Slot_D1.00",
        "Edge_Cuts",
    ];
    let target_layers: Vec<String> = if layers.is_empty() {
        default_layers.iter().map(|s| (*s).to_string()).collect()
    } else {
        sort_and_dedup_layers(layers)
    };

    let clean_prefix = sanitize_prefix(file_prefix);
    let base_prefix = if clean_prefix.is_empty() {
        "pcb".to_string()
    } else {
        clean_prefix.clone()
    };

    let mut out = String::from(
        "##\r\n\
## NCVC: Layer to Cutting Condition Map (ReadKiCad)\r\n\
##\r\n",
    );

    for (idx, layer) in target_layers.iter().enumerate() {
        let (nci_file, forced_z, drill_z_flag) =
            if layer == "Edge_Cuts" || layer == "Mill_Hole" || layer.starts_with("Slot_") {
                (format!(".\\{}_edge.nci", base_prefix), params.edge_deep_final, 0)
            } else if layer.starts_with("Drill_") {
                (format!(".\\{}_drill.nci", base_prefix), params.drill_z, 1)
            } else {
                (format!(".\\{}_copper.nci", base_prefix), params.copper_zcut, 0)
            };

        let ncd_name = if clean_prefix.is_empty() {
            format!(".\\{}.ncd", layer)
        } else {
            format!(".\\{}_{}.ncd", clean_prefix, layer)
        };

        out.push_str(&format!(
            "{}, 1, {}, {:.3}, {}, 1, {}, {}, , \r\n",
            layer,
            nci_file,
            forced_z,
            drill_z_flag,
            ncd_name,
            idx + 1
        ));
    }

    out
}

pub fn render_layers_ncl(layers: &[String], params: &RkCuttingParams) -> String {
    render_layers_ncl_with_prefix(layers, params, "")
}

pub fn export_nci_and_ncl_with_prefix(
    output_dir: &Path,
    ncl_filename: &str,
    layers: &[String],
    params: &RkCuttingParams,
    file_prefix: &str,
) -> Result<(), String> {
    if !output_dir.exists() {
        fs::create_dir_all(output_dir)
            .map_err(|e| format!("出力フォルダの作成に失敗しました: {}", e))?;
    }

    let clean_prefix = sanitize_prefix(file_prefix);
    let base_prefix = if clean_prefix.is_empty() {
        "pcb".to_string()
    } else {
        clean_prefix.clone()
    };

    let ncl_name = if ncl_filename.trim().is_empty() {
        format!("{}_layers.ncl", base_prefix)
    } else {
        ncl_filename.trim().to_string()
    };

    let copper_name = format!("{}_copper.nci", base_prefix);
    let edge_name = format!("{}_edge.nci", base_prefix);
    let drill_name = format!("{}_drill.nci", base_prefix);

    fs::write(output_dir.join(&copper_name), render_copper_nci(params))
        .map_err(|e| format!("{} の書き出しに失敗しました: {}", copper_name, e))?;
    fs::write(output_dir.join(&edge_name), render_edge_nci(params))
        .map_err(|e| format!("{} の書き出しに失敗しました: {}", edge_name, e))?;
    fs::write(output_dir.join(&drill_name), render_drill_nci(params))
        .map_err(|e| format!("{} の書き出しに失敗しました: {}", drill_name, e))?;
    fs::write(
        output_dir.join(&ncl_name),
        render_layers_ncl_with_prefix(layers, params, &clean_prefix),
    )
    .map_err(|e| format!("{} の書き出しに失敗しました: {}", ncl_name, e))?;

    Ok(())
}

pub fn export_nci_and_ncl(
    output_dir: &Path,
    ncl_filename: &str,
    layers: &[String],
    params: &RkCuttingParams,
) -> Result<(), String> {
    export_nci_and_ncl_with_prefix(output_dir, ncl_filename, layers, params, "")
}
