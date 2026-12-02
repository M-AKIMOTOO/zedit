# zedit

ZIP の中のテキストを、展開せずに開いて編集するデスクトップエディター。
C で実装し、Makefile の標準 C コンパイラーは GCC です。

左側で ZIP の項目を選択し、右側でテキストを編集します。複数の項目の変更を保持し、
「Save」で ZIP にまとめて保存できます。「Save As」で別の ZIP に保存することもできます。

| OS | GUI | 成果物 | この環境での確認 |
| --- | --- | --- | --- |
| Windows 11 x64 | Win32 / RichEdit | build/zedit.exe | MinGW-w64 GCC クロスビルド、Wine で GUI と端末での編集・保存 |
| Linux | GTK3 | build/zedit | GCC ビルド、Xvfb で GUI 操作 |
| macOS 11 以降 | Cocoa / NSTextView | build/zedit.app | ソースとビルド手順を用意。Mac でのビルド・実行は未確認 |

Windows 11 実機と macOS での動作確認はまだ行っていません。

## ビルド

ZIP の読み書きは内蔵の C 実装を使用します。

### Linux

GCC、GNU Make、pkg-config、GTK3 開発パッケージが必要です。
Ubuntu / Debian の GTK3 開発パッケージ名は libgtk-3-dev です。

    make
    ./build/zedit
    ./build/zedit /path/to/archive.zip

Linux 版の実行環境には GTK3 が必要です。

### Windows 11

MinGW-w64 の gcc を PATH に入れ、コマンドプロンプトまたは PowerShell で次を実行します。

    .\build.bat
    .\build\zedit.exe

ZIP ファイルを実行ファイルに渡して起動することもできます。

    .\build\zedit.exe "C:\path\archive.zip"

ZIP 処理用 DLL や GUI 用 DLL の同梱は不要です。Windows 標準の RichEdit を使用します。

Linux / macOS から Windows x64 版を作るには、MinGW-w64 の `x86_64-w64-mingw32-gcc` を用意します。

    make windows

出力は build/zedit.exe です。Windows SDK の追加インストールは不要です。

### macOS

Mac 上で Make と Xcode Command Line Tools を使用します。C ファイル用に GNU GCC を指定する場合は `make macos CC=gcc-15` のようにインストールしたコマンドを渡してください。Cocoa の Objective-C 部分は ARC 対応の Clang でビルドします。
Apple Silicon / Intel のどちらも、ビルドした Mac のアーキテクチャが対象です。

    make macos
    open build/zedit.app

.app は未署名です。公開配布用の署名・公証は含みません。

## 操作

`zedit -h` または `zedit --help` で起動オプションを表示できます。

- Open ZIP：ZIP を開く。Ctrl+O / macOS は Command+O。
- Save：変更した全項目を ZIP に保存。Ctrl+S / Command+S。
- Save As：別の ZIP に保存。Ctrl+Shift+S / Command+Shift+S。
- Undo / Redo：Ctrl+Z / Ctrl+Shift+Z。macOS は Command。Windows は RichEdit 標準の操作。
- Windows / Linux は ZIP のウィンドウへのドロップにも対応。
- 未保存の変更がある状態で開き直す・終了すると、保存／破棄／キャンセルを選択。

フォルダーやバイナリを選ぶと、編集できない理由を下部に表示します。
Linux の Undo 履歴は表示中の項目について保持し、最大64段階・合計約16 MiBです。
項目を切り替えると、その項目の Undo 履歴は初期化します。未保存の変更自体は残ります。

## ZIP の扱いと現在の範囲

- 編集対象は UTF-8 のテキスト（BOM 有無とも対応）、1項目あたり32 MiBまで。
- Store / Deflate の展開に対応。ZIP をディスク上のフォルダーに展開する処理はありません。
- 未編集の項目は、圧縮データを展開・再圧縮せずコピーします。
- 項目の順序、重複した名前、タイムスタンプ、属性、extra field、項目コメント、
  ZIP 全体のコメントを保持します。名前の生バイト列も変更しません。
- 編集した項目は Store（無圧縮）で書き直します。保存後に ZIP のサイズが増えることがあります。
- UTF-8 BOM と、最初の改行に基づく LF / CRLF / CR を保持します。
  改行が混在する項目を編集した場合は、最初の形式に統一します。
- 保存時は同じディレクトリに一時ファイルを作り、書き込み完了後に置き換えます。
  書き込み前と置き換え直前に、元ファイルの識別子・サイズ・更新時刻・変更時刻と、
  中央ディレクトリおよび ZIP 末尾レコード（コメントを含む）の CRC を照合します。
- ファイル名は UTF-8、そうでなければ CP437 として表示します。
  CP932 のファイル名の正しい表示、Shift_JIS / UTF-16 の本文編集には未対応です。
- 暗号化された項目は編集できません。未編集なら保存時にそのまま保持します。
- 単一ファイルの ZIP32 / ZIP64 を読み書きできます。4 GiB を超える ZIP と、65,535 項目を超える ZIP に対応します。分割 ZIP は対象外です。
- 開くときは中央ディレクトリから名前と位置を読み取ります。各項目のローカルヘッダーは本文を読むとき、または保存先に書き出すときに検証します。
- 保存時は未編集のデータを64 KiBずつ一時ファイルへコピーします。メモリ使用量は主に項目数・名前の長さ・編集中のテキスト量に応じて増えます。保存先には出力 ZIP 1個分の空き容量が必要です。
- 通常の ZIP が対象です。JAR 等の署名の維持・再署名は行いません。

## 検証

Python 3 を使用し、C の ZIP 処理が書いたファイルを Python 標準の zipfile で読み直します。

    make test

GCC の AddressSanitizer / UndefinedBehaviorSanitizer で同じ検証を行う場合：

    make test-sanitize

Linux GUI の編集・項目切り替え・保存・Undo / Redo を検証する場合
（GTK3 と Xvfb が必要）：

    make test-gtk

Windows GUI を Wine で検証する場合（Wine と Xvfb が必要）：

    make test-windows

Wine の設定はテスト専用の一時ディレクトリに作成します。

## ソース構成

- src/zip.c / src/zip.h：ZIP32 / ZIP64 の読み書き、Deflate 展開、CRC、UTF-8 と改行、保存処理。
- src/win32.c：Windows の GUI。
- src/macos.m：macOS の GUI。Cocoa を使うため、このファイルのみ Objective-C。
- src/gtk.c / src/entry_list.c：Linux の GUI と、ZIP の索引を参照して表示する項目一覧。
- src/fast_view.c / src/fast_view.h：可視行だけを Pango で描画する Linux 用エディター。
- src/terminal.c、src/term_io.c、src/term_text.c は端末画面、入出力、本文編集を担当します。
- src/search.c、src/paths.c は GTK 版と端末版で検索・置換とフォルダー探索を共有します。
- packaging/Info.plist：macOS .app の情報。
- tests/：ZIP の互換性検証と Linux / Windows の GUI 操作検証。

## 大きなテキストの表示

Linux 版は全文を GtkTextBuffer に保持し、画面に見える行だけを Pango でレイアウト・描画します。
行数に比例する全画面外のレイアウトを避けるため、大きな TSV も速く表示できます。
選択、クリップボード、キーボード移動、日本語の IME 入力、Undo / Redo に対応します。
Undo / Redo は挿入・削除の差分を記録し、最大64操作または履歴16 MiBまで保持します。

指定の 20230930.zip（TSV は約3.6 MB、26,570行）で、最初の本文描画までの時間は、
従来の GtkTextView の約1.3秒から約0.06秒になりました。
これは同じ Linux / Xvfb 環境での計測値で、起動時のデスクトップ環境の待ち時間は含みません。

    make benchmark ZIP=../angcheck/20230930.zip

従来の GtkTextView と比較する場合：

    make benchmark ZIP=../angcheck/20230930.zip BENCH_ARGS=--native-text-view

ベンチマークは読み込みとメモリー上の編集だけを行います。対象 ZIP は保存しません。
layout の表示値にはイベント処理待ち100 msを含みます。first paint は待ち時間を除く本文描画までの時間です。

Linux で標準 GtkTextView の支援技術インターフェイス等が必要な場合は、次のモードを使用できます。

    ./build/zedit --native-text-view archive.zip

可視行エディターの検証（キー操作、日本語入力のコミット、選択、クリップボード、
タブ・空行、スクロール・描画、読み取り専用）：

    make test-fast-view
    make test-fast-view-sanitize

後者は GTK 自体のプロセス終了時キャッシュを対象外にして、アドレス・未定義動作を検査します。

## Linux の編集ショートカット

| キー | 操作 |
| --- | --- |
| Ctrl+A | 全選択 |
| Ctrl+C / Ctrl+V | コピー / 貼り付け |
| Ctrl+F | 検索バー |
| Ctrl+H | 検索・置換バー |
| Ctrl+D | カーソル行を複製（列位置を維持） |
| Enter（検索欄）/ F3 / Ctrl+G | 次を検索。末尾から先頭へ循環 |
| Shift+F3 / Ctrl+Shift+G | 前を検索 |
| Escape | 検索バーを閉じて本文へ戻る |

検索・置換は大文字・小文字を区別する文字列検索です。検索バーで範囲を選べます。

- **Current entry** は現在のテキストを対象にします。Replace All と行複製は Ctrl+Z で1操作ずつ戻せます。
- **All ZIP entries** は開いている ZIP の全テキスト項目を対象にします。Next / Previous は項目をまたいで循環し、Replace All は対象を一括で編集します。変更は Save で ZIP に書き込みます。Ctrl+Z は表示中の項目に作用します。
- **Search ZIP Folder…** は選んだフォルダーとサブフォルダー内の ZIP を検索し、ZIP・項目ごとの一致件数を表示します。**Replace in ZIP Folder…** は同じ範囲のプレビューを表示し、**Replace and Save** を選ぶと ZIP ごとに置換して保存します。フォルダー操作はディスク上の ZIP を読み込み、シンボリックリンクと編集できない項目をスキップします。プレビュー後に変更された ZIP は保存時にエラーとして報告されます。途中で取り消した場合は、すでに保存された ZIP の変更が残ります。

## ~/bin へのインストール

    make install

必要なら先にビルドし、実行ファイルを ~/bin/zedit に配置します。sudo は不要です。

    zedit archive.zip

インストール先を変える場合：

    make install BINDIR=/path/to/bin

PREFIX（標準はホームディレクトリ）と DESTDIR にも対応します。

## 追加の高速化

CRC-32 は slicing-by-8、Deflate は9ビットの Huffman 参照表を使用します。
ASCII 主体のテキストと改行変換にも高速経路を設けています。

Linux では開いた項目の GtkTextBuffer を再利用します。
最大8項目、推定64 MiBを目安に古いバッファから退避します。未保存の変更は ZIP の編集データに保持されます。
Undo 履歴は従来どおり表示中の項目が対象です。

20230930.zip を同じ Linux / Xvfb 環境で測定した追加改善の結果：

| 操作 | 追加改善前 | 追加改善後 |
| --- | --- | --- |
| 最初の本文描画 | 約62 ms | 約40 ms |
| 一度開いたTSVへ戻る処理 | 約40 ms | 約1.8 ms |

後者は項目切り替え処理の時間で、画面更新の待ち時間を含みません。
キャッシュ退避、未保存データ、開き直し、遅延したクリップボード挿入も GUI テストで検証します。

    make test-gtk-sanitize
    make test-gtk-native

## 大容量 ZIP とフォルダー一括処理

Linux と Windows の項目一覧は表示する行の名前を索引から取得します。Linux のフォルダー検索は、ZIP を見つけた順に1個ずつ開きます。一括置換では、1項目の置換結果を一時 ZIP に書くたびに本文用のメモリを解放します。

同じ Linux 環境で、変更前後を GCC の `-O2` でビルドして各3回測定した中央値です。GUI は Xvfb 上で、起動処理の開始から最初の本文描画までを測定しました。RAM は各プロセスの最大 RSS です。

| 操作 | 時間（変更前 → 変更後） | ピーク RAM（変更前 → 変更後） |
| --- | --- | --- |
| 256 MiB の ZIP を開く（ZIP 処理のみ） | 175 ms → 3 ms | 257 MiB → 1.3 MiB |
| 同じ ZIP の小さなテキストを編集して別名保存（ZIP 処理のみ） | 503 ms → 312 ms | 514 MiB → 1.6 MiB |
| 1万項目の ZIP を指定して GUI を起動 | 8.21 秒 → 0.21 秒 | 165 MiB → 94 MiB |
| 200個の ZIP のフォルダー置換プレビュー | 647 ms → 18 ms | 11.8 MiB → 10.7 MiB |

1万項目の GUI 計測でのプロセス CPU 時間は 8.35 秒から 0.23 秒になりました。ZIP を指定しない GUI の初回描画は 267 ms から 260 ms でした。フォルダー計測の各 ZIP には、検索語を含む短いテキストと、先頭に NUL を含む1 MiB の無圧縮バイナリを格納しています。

手元の ZIP で起動から初回描画までを測定するには、次を実行します。

    make benchmark ZIP=/path/to/archive.zip BENCH_ARGS=--startup-only

## ターミナル画面で編集する

    zedit -t archive.zip
    zedit --terminal

左に項目一覧、右に本文、上に操作ボタンを表示します。ZIP を省略した場合は Ctrl+O で選べます。画面サーバーや Vim は不要です。GUI と同じ ZIP 処理で、編集した項目をまとめて保存します。

| 操作 | キー |
| --- | --- |
| 一覧と本文を切り替える | F5 または Shift+Tab。一覧では矢印で選び、Enter で編集 |
| 開く／保存／別名で保存／終了 | Ctrl+O ／ Ctrl+S ／ F2 ／ Ctrl+Q |
| コピー／切り取り／貼り付け | Ctrl+C ／ Ctrl+X ／ Ctrl+V。端末の貼り付けも使用可能 |
| 元に戻す／やり直す／行を複製 | Ctrl+Z ／ Ctrl+Y ／ Ctrl+D |
| 検索／置換 | Ctrl+F ／ F4。Tab で検索語と置換文字列を切り替える |
| 次／前の一致、検索範囲の切り替え | F3 ／ F11、F6 で現在の項目と ZIP 全体を切り替える |
| 1件／すべて置換 | F7 ／ F8 |
| フォルダー内の ZIP を検索／置換 | F9 ／ F10。プレビューで Y を押すと保存 |
| 操作一覧 | F1 |

マウス対応端末ではボタンのクリック、一覧の選択、本文のドラッグ選択、ホイールスクロールも使えます。日本語の入力には端末の IME を使います。SSH などでは端末側の貼り付け操作が使えます。

Windows のコマンドプロンプトでは `start "" /b /wait zedit.exe -t archive.zip`、macOS の .app からは `./build/zedit.app/Contents/MacOS/zedit -t archive.zip` で起動できます。Linux の疑似端末での操作テストは `make test-terminal` で実行できます。

## ターミナルの Vim で開く

    zedit -v archive.zip
    zedit --vim archive.zip

GUI を初期化せず、現在のターミナルで vim を起動します。Linux では DISPLAY がなくても使えます。
Vim 標準の ZIP プラグインがファイル一覧の表示と ZIP への保存を担当します。
vim、unzip、zip が PATH にあり、Vim の ZIP プラグインが有効であることが必要です。

- 一覧で j / k または矢印キーで移動し、Enter でファイルを開きます。
- :w で編集内容を ZIP に保存します。
- :q で項目を閉じて一覧へ戻り、:qa で Vim を終了します。
- 通常の Vim 設定、検索、置換、Undo を利用できます。

    zedit --vim ../angcheck/20230930.zip

Vim モードの読み書きは外部の Vim / zip / unzip に委ねるため、
GUI 版の独自 ZIP 保存処理や UTF-8・サイズ制限とは別の動作になります。

Windows の GUI 実行ファイルをコマンドプロンプトから同じコンソールで待機させる場合：

    start "" /b /wait zedit.exe --vim archive.zip

Windows 向けはクロスビルド確認済みですが、Vim モードの実機動作は未確認です。

Vim 起動・引数・終了コード・実際の ZIP 閲覧と保存を検証する場合：

    make test-vim

テストは一時 ZIP を使い、画面サーバーなしで実行します。
