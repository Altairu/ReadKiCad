# テスト用 fixture

KiCad 実機 (`kicad-cli.exe` 8.0.3 / 9.0.1) から最小の `.kicad_pcb` をエクスポートして生成した Gerber / Excellon ファイルです。

| ファイル | 生成元 | 内容 |
| --- | --- | --- |
| kicad8_Edge_Cuts.gm1 | KiCad 8.0.3 (`kicad-cli`) | 20 x 10 mm の矩形外形 |
| kicad9_F_Cu.gtl | KiCad 9.0.1 (`kicad-cli`) | 直径 1.6 mm ビア 2 個と幅 0.5 mm の配線 |
| kicad7_PTH.drl | KiCad 9.0.1 (`kicad-cli`) | 直径 0.8 mm の PTH 穴 2 個 (Excellon) |

出典は本リポジトリの作者が KiCad CLI で生成したものであり、リポジトリと同じライセンスで利用できます。
