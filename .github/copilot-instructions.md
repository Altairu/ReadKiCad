# Copilot Instructions

## 言語ルール
- PR のタイトル、説明、レビューコメント、コミットメッセージはすべて日本語で記述してください。
- コード内のコメントおよびユーザー向けエラーメッセージも日本語で記述してください。

## プロジェクト構成
- `rust_core/`: RS-274X ガーバー / Excellon ドリルのパーサーおよび幾何変換コア（Rust）
- `cpp_addin/`: NCVC 連携用の Win32 C++ DLL（`ReadKiCad.dll`）
- `presets/`: NCVC 用切削条件テンプレート（`.nci` / `.ncl`）

## テスト・確認
- `rust_core` を変更した場合は、`rust_core` ディレクトリで `cargo test` を実行し、既存のテストおよび追加したテストがすべて通ることを確認してください。
- 新しい挙動やバグ修正を行った場合は、対応するユニットテストを `rust_core` に追加してください。
- C ABI（`rust_core/src/lib.rs` の `extern "C"` 関数や構造体）を変更する場合は、`cpp_addin/readkicad_core.h` との整合性を必ず維持してください。
