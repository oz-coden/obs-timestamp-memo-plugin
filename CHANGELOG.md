# Changelog

[日本語](#日本語) / English

## Unreleased

### Added

- Manually triggered Release workflow with an explicit version, build-only and
  draft options, validated platform archives and SHA-256 checksums.
- Undo/Redo for marker insertion, deletion, label, memo and type changes, with
  standard platform shortcuts and bounded, per-document history.
- Per-document Unsaved management: save a JSON copy, export, or explicitly
  discard recovery data after confirmation.
- English and Japanese UI, notifications, diagnostics and hotkey descriptions
  through OBS localization.

### Changed

- Installation-focused bilingual README, with technical details in SPEC.md and
  separate build/release guides. Windows ZIPs now use OBS's installation layout.
- Recording timestamps use the rendered video clock calibrated to recording
  packet CTS/PTS, rather than the count of packets already delivered by the
  encoder. Pause freezes the clock; resume excludes the paused interval.
- Target OBS Studio 33.0.3 and the OBS 33 plugin layout on Windows and Linux.
- Start recovery on the first marker. Skip automatic output for empty segments,
  including those cleared before a split, stop or shutdown.
- Localize default labels, export controls and notifications via OBS. Only
  customized labels are persisted.
- **Breaking change** — Settings use schema 2 and JSON documents and journals
  use 2.0.0. Settings and hotkeys are read only from the module directory.
  Export needed notes with the previous build before upgrading.
- Automatic non-JSON exports use an alternate filename when the target already
  exists, preserving files from other sessions or tools.
- Markdown exports show the video basename instead of its absolute path and
  escape labels, comments and line breaks.
- CSV separates sequential `Index` from persistent `Marker ID`. Potential
  spreadsheet formulas and leading apostrophes receive an export-only apostrophe
  prefix; the stored document is unchanged.

### Fixed

- Stop and shutdown process queued marker hotkeys and resolve the recording
  path before releasing the output. Old hotkeys cannot create a JSON file for
  the next empty recording.
- Late video metadata and encoder changes preserve marker timing across splits.
- Reopening a recovery journal keeps one owner. Save and Export protect live
  recovery files. Resuming after the memory limit keeps carried markers in the
  current split segment.
- Clear and context-menu actions check for intervening edits. Deleting a marker
  now saves the change once.

- Unsaved menu actions reject a changed current document, preventing a stale
  menu from saving, exporting or discarding a different recording.
- Automatic JSON OFF retains unsaved documents after stop/split and keeps them
  discoverable after a normal restart when recovery storage is writable.
- Delayed split notifications move markers at or beyond the boundary into the
  new segment and recalculate relative frames, milliseconds and timecodes.
- Important warnings remain visible when ordinary success notifications are off.
- Custom labels survive marker type changes.
- Automatic JSON OFF no longer creates permanent JSON during later edits;
  recovery journals remain enabled, and explicit Save/Export is still available.
- Invalid JSON reports the affected marker, field and expected/actual values
  without partially replacing the current document.
- Failed saves retain recoverable documents across stop, split and later
  recordings. Conflicting recovery documents do not silently overwrite another
  session's JSON.
- Reopening Export captures the latest document, while a single file-export
  operation retains its starting snapshot through the file dialog.
- Export and Settings are reusable modeless windows. Successful clipboard copies
  no longer require dismissing a dialog.
- Startup, output/callback lifetime and cross-platform build regressions are
  covered by domain, application and Qt/OBS-stub tests in CI.

### Compatibility and timing notes

- Presentation-time estimation does not guarantee exact player/NLE frame
  alignment. Encoder settings, preview latency, pause cutoff and muxer split
  boundaries require measurement against actual recordings. Raw/video-only
  outputs use an estimated recording-start origin and show a warning.
- EDL/XML NLE compatibility remains unverified. CSV's explicit column and text
  protection changes may affect existing import scripts.
- YouTube/timestamp-list output keeps existing marker behavior; it does not
  enforce YouTube chapter eligibility rules or filter marker types.
- Streaming-only timestamps are not implemented.

## 日本語

### 未リリース

#### 追加

- バージョンを指定して手動実行するReleaseワークフローを追加。公開しないビルド確認・
  下書き公開、OS別アーカイブの検証とSHA-256チェックサムに対応します。
- markerの追加・削除・label・memo・type変更にUndo/Redoを追加。OS標準の
  ショートカットに対応し、文書ごとの履歴量に上限を設けました。
- Unsaved文書ごとにJSON別名保存・Export・確認付きDiscardを追加しました。
- OBSの言語設定に合わせた英語・日本語のUI、通知、診断、hotkey説明を追加しました。

#### 変更

- READMEを日英の導入・利用案内へ整理し、詳細仕様をSPEC.md、ビルド・公開手順をdocsへ分離。
  Windows ZIPの構成をOBSへコピーして導入できる配置に変更しました。
- 打刻時刻をencoder送出packet数ではなく、packet CTS/PTSで校正した描画video clock
  から求める方式へ変更。pause中は固定し、resume後は停止期間を除外します。
- OBS Studio 33.0.3向けに更新し、WindowsとLinuxの配布物をOBS 33の配置に合わせました。
- 最初の打刻で復旧記録を開始し、分割・停止・終了時にマーカーが0件の区間は自動出力を省きます。
- 初期ラベル、出力画面、通知をOBSの言語で表示し、変更したラベルだけを設定に保存します。
- **破壊的変更** — 設定は形式2、JSONと復旧ジャーナルは形式2.0.0に統一しました。
  設定とホットキーはプラグイン専用フォルダから読み込みます。更新前に旧版で必要なメモを書き出してください。
- 自動非JSON Exportは既存ファイルがあれば別名を使い、他session・他ツールの出力を保護します。
- Markdownの動画情報は絶対pathからbasenameへ変更し、label・comment・改行をescapeします。
- CSVの連番`Index`と永続`Marker ID`を分離。数式として解釈され得る文字列と先頭の
  apostropheにExport時だけapostropheを追加し、保存文書自体は変更しません。

#### 修正

- 録画停止・OBS終了時に、処理待ちの打刻と録画先の確認を済ませてから出力を解放します。
  直前のホットキーが次の録画に混ざって空の録画にJSONが作られる問題を修正しました。
- 映像情報の取得が遅れた場合やエンコーダー変更後の分割でも打刻時刻を維持します。
- 復旧ジャーナルを開き直したときの未保存一覧の重複と、保存・Exportによる復旧ファイルの上書きを防ぎます。
  メモリ上限で停止した打刻を再開したときも、分割後のマーカーを同じ文書に保持します。
- 全削除の確認中や右クリックメニュー表示中の変更を検出し、1件削除時の二重保存も修正しました。

- 未保存メニューを開いている間に現在の文書が変わった場合は操作を中断し、別の録画を
  保存・Export・破棄することを防ぎます。
- 自動JSON OFFでも停止・分割後の文書を未保存として保持し、復旧先へ書き込める場合は
  OBSの通常再起動後も未保存一覧から救済できます。
- 分割通知が遅れた場合、境界以降のmarkerを新しいsegmentへ移し、相対frame・ms・
  timecodeを再計算します。
- 通常通知OFFでも重要警告を表示。type変更時にはcustom labelを保持します。
- 自動JSON OFFでは停止後の編集で恒久JSONを生成せず、復旧journalだけを更新します。
  明示的なSave/Exportは引き続き利用できます。
- 不正JSONはmarker・field・expected/actualを表示し、現在の正常文書を保持します。
- 保存失敗した文書を停止・分割・次回録画で失わず、復旧時の別session JSON上書きを防ぎます。
- Exportの再操作は最新文書を取得し、file dialog中は操作開始時のsnapshotを保持します。
- Export/Settingsを再利用可能なmodeless画面にし、Clipboard成功時のOK画面をなくしました。
- 起動・output/callbackの寿命・各OSビルドの回帰を3層テストとCIで検証します。

#### 互換性・精度の注意

- 時刻はpresentation timeの推定であり、player/NLEでの完全なframe一致を保証しません。
  encoder設定、preview遅延、pause cutoff、実muxerの分割境界は録画ファイルでの実測が必要です。
  raw/video-only outputは録画開始点の推定を利用し、警告を表示します。
- EDL/XMLのNLE互換性は未検証です。CSVの列・文字列保護の変更は既存import処理に影響し得ます。
- YouTube用を兼ねたtimestamp listは従来のmarker出力を維持し、章の認識条件の強制や
  marker typeによるfilterを行いません。
- 配信だけを対象とするtimestampは未実装です。
