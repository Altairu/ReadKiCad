# ReadKiCad

NCVC.SDK を用いた KiCad 出力データ読み込みアドインです。RS-274X ガーバーおよび Excellon ドリルの解析と幾何変換には AltairCAM 由来の Rust コアを利用し、NCVC との接続部を Win32 C++ DLL として実装しています。

![ReadKiCad 読み込み画面](images/image.png)

![G コード生成](images/image2.png)

## ダウンロード

GitHub の [Releases ページ](https://github.com/Altairu/ReadKiCad/releases) からビルド済みの `ReadKiCad.dll` または `ReadKiCad-windows-x64.zip` をダウンロードできます。

具体的な操作手順や推奨パラメータ、NCVC 側での G コード変換方法については [使い方ガイド (USAGE.md)](USAGE.md) を参照してください。

## 主な機能

* 複数ファイル一括インポートと自動補完
  * メニューの `KiCadデータを開く...` から銅箔ガーバー / 外形ガーバー / ドリル (PTH) / ドリル (NPTH) を指定し、1 つの NCVC ドキュメントへレイヤ別に取り込みます。
  * いずれか 1 つのファイルを選ぶと、同じフォルダ内の対応ファイルをファイル名から自動補完します。
  * 各欄で指定されたファイル種別をそのまま優先するため、ファイル名に依存せず確実に処理できます。
* 裏面ミラー反転
  * 外形（なければ全体）の中心を基準に左右反転または上下反転を行います。
* 銅箔アイソレーション生成と線分間引き
  * RS-274X 描画順での Dark / Clear 極性合成と標準アパーチャ穴径に対応し、ツール径 / 周回数 / オーバーラップを指定して銅箔のアイソレーション輪郭を生成します。
  * Ramer-Douglas-Peucker 法による線分間引きで頂点数を削減できます。
* 基板外形カットのマージンと保持タブ生成
  * カット位置を元図形のまま / 線上カット / 外側カット / 内側カットから選択でき、ツール径に応じたオフセットと余白マージンを付与できます。
  * 内部くり抜き穴や円フラッシュ外形にも対応し、外周に対してのみ上下 2 箇所 / 左右 2 箇所 / 上下左右 4 箇所の保持タブを設けます。
* 設定ダイアログとレジストリ保存
  * オプションメニューの `ReadKiCadオプション設定...` から既定設定を編集でき、設定はレジストリへ保存されてドラッグアンドドロップ読み込み時にも適用されます。
* 切削条件テンプレートと .nci / .ncl 書き出し
  * `presets/` フォルダに銅箔用 (`pcb_copper.nci`) / 外形用 (`pcb_edge.nci`) / ドリル用 (`pcb_drill.nci`) のテンプレートとレイヤ対応表サンプル (`pcb_layers_sample.ncl`) を同梱しています。
  * プラグイン画面の `切削条件設定 (.nci)...` から各パラメータを編集して保存し、任意のフォルダへの書き出しや、読み込み時の基板フォルダへの自動出力を行えます。
  * 基板名を出力ファイル名に付ける設定を有効にすると、複数基板を同じフォルダへ出力しても上書きを防げます。
  * 出力した `.ncl` は銅箔 / ドリル径昇順 / 長穴 / 外形の切削順に自動整列されており、NCVC の `変換` メニューにある `レイヤごとの複数条件` (`Ctrl+F7`) で読み込むと各レイヤへ切削条件が一括割り当てされます。

## 前提条件

* Visual Studio 2022 / 2026 (C++ ビルドツール)
* Rust (`rustc` / `cargo`)
* `NCVC.SDK` のヘッダと 64bit 用 `NCVC.lib`

## ビルド方法

独立したリポジトリとしてビルドする場合は、`-SdkDir` オプションまたは環境変数 `NCVC_SDK_DIR` で `NCVC.SDK` のルートディレクトリを指定します。

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -SdkDir "C:\path\to\NCVC.SDK"
```

インクルードファイルとライブラリファイルを別々に管理している場合は、`-IncludeDir` / `-LibDir` オプション（または環境変数 `NCVC_SDK_INCLUDE_DIR` / `NCVC_SDK_LIB_DIR`）で個別に指定することもできます。

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -IncludeDir "C:\path\to\include" -LibDir "C:\path\to\lib\x64"
```

親ディレクトリに `NCVC.SDK` または `_deps` がある環境では引数なしでビルドできます。

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

完了すると `cpp_addin\x64\Release\ReadKiCad.dll` が生成されます。

## テスト方法

```powershell
cd rust_core
cargo test
```

## リリース作成手順

`v` から始まるバージョンタグをプッシュすると、GitHub Actions が Windows x64 用 `ReadKiCad.dll` および配布アーカイブをビルドして自動で Releases に公開します。

```powershell
git tag v0.3.1
git push origin v0.3.1
```

## NCVC への導入手順

* 64bit 版 `NCVC.exe` と同じフォルダに `ReadKiCad.dll` をコピーします（アドイン情報画面に説明を表示する場合は `ReadKiCad.txt` も同じフォルダへコピーします）。
* NCVC を起動し、ファイルメニューのアドイン項目に `KiCadデータを開く...`、オプションメニューのアドイン項目に `ReadKiCadオプション設定...` が追加されていること、または `.gbr` / `.drl` / `.xln` / `.exc` / `.gbl` / `.gtl` / `.gm1` / `.gko` ファイルをドラッグアンドドロップで開けることを確認します。

## 対応フォーマット

* 基板外形ガーバー (`Edge_Cuts` / `outline` / `boardoutline` / `profile` を含むファイル名、または `.gm1` / `.gko`)
  * `Edge_Cuts` レイヤへ取り込みます。
* 銅箔ガーバー (`B_Cu` / `CuBottom` / `.gbl` / `F_Cu` / `CuTop` / `.gtl` / `.gbr`)
  * Dark 極性の結合と Clear 極性の減算を描画順で行った統合銅箔輪郭またはアイソレーション輪郭を生成し、`B_Cu` / `F_Cu` / `Copper`（アイソレーション時は末尾に `_Iso`）レイヤへ取り込みます。
  * 矩形・長円・多角形・マクロアパーチャによる `D01` 直線描画は開始位置と終了位置の凸包ポリゴンとして掃引します。非円形アパーチャでの円弧描画は微小線分分割による多角形掃引として生成します (マクロ内の負の露光プリミティブは掃引時には無視されます)。
* Excellon ドリル (`.drl` / `.xln` / `.exc`)
  * ドリル穴をツール径別の `Drill_D{径}` レイヤの円または点として、長穴スロットを `Slot_D{径}` レイヤの線分として取り込みます。

## ライセンス

本ソフトウェアは MIT License のもとで公開しています。詳細は [LICENSE](LICENSE) を参照してください。サードパーティのライセンスおよび帰属表記は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。
