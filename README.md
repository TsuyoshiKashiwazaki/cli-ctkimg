# ctkimg

[![Version 1.0.1](https://img.shields.io/badge/version-1.0.1-blue.svg)](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/tag/v1.0.1)
[![動作確認済み：Linux x64・Windows x64](https://img.shields.io/badge/tested-Linux_x64_%7C_Windows_x64-22863a.svg)](#ダウンロード)
[![ビルドのみ：macOS arm64](https://img.shields.io/badge/build_only-macOS_arm64-8250df.svg)](#ダウンロード)
[![出力形式：WebP・AVIF・JPEG 2000・JPEG XR・PNG](https://img.shields.io/badge/output-WebP_%7C_AVIF_%7C_JPEG_2000_%7C_JPEG_XR_%7C_PNG-0969da.svg)](#対応形式)

**[ダウンロード](#ダウンロード)｜[マニュアル](https://tsuyoshikashiwazaki.github.io/wp-plugin-kashiwazaki-seo-next-gen-images/ctkimg.html)｜[リリース一覧](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases)｜[ライセンス](#使用ライブラリとライセンス)**

ctkimg は、JPEG や PNG を **WebP・AVIF・JPEG 2000・JPEG XR** に変換するコマンドラインツールです。4 形式の相互変換と PNG への書き出しにも対応しています。元画像に入っている撮影日時・位置情報・撮影者・著作権表示などの情報（EXIF・XMP）は、変換後の画像に引き継ぎます。元画像はそのまま残し、出力先に同名のファイルがあれば上書きせずに終了します。

[WordPress で使う](#wordpress-で使う) · [コマンドで変換する](#コマンドで変換する) · [PHP から呼び出す](#php-から呼び出す) · [ソースからビルドする](#ソースからビルドする)

## ダウンロード

**下の ZIP を解凍すれば、ビルドは不要です。** 実行ファイルは 1 つです。Rust や画像変換ライブラリを別途インストールする必要はありません。

| ダウンロード | 実行ファイル | 動作確認 |
| --- | --- | --- |
| [Linux x86_64（ZIP）](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/ctkimg-linux-x86_64.zip) | `ctkimg` | Ubuntu 24.04 で画像変換を確認 |
| [Windows x64（ZIP）](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/ctkimg-windows-x86_64.zip) | `ctkimg.exe` | Windows 11・NTFS で画像変換を確認 |
| [macOS 13 以降・Apple Silicon（ZIP）](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/ctkimg-macos-arm64.zip) | `ctkimg` | 試験用。実機未確認、Developer ID 署名・公証なし |

**WordPress で使う場合は、手元のパソコンではなく、サーバーの OS と CPU に合わせてください。** 例えば、Windows のパソコンから Linux x86_64 のレンタルサーバーを管理する場合は、Linux 用を選びます。不明な場合は、契約先のサーバー情報をご確認ください。

GitHub の「Code → Download ZIP」と「Source code」は開発用のソースコードです。実行ファイルは上の表からダウンロードしてください。[SHA-256 一覧](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/SHA256SUMS.txt)で ZIP の内容が配布時と同じか照合できます。

## WordPress で使う

[Kashiwazaki SEO Next-Gen Images](https://github.com/TsuyoshiKashiwazaki/wp-plugin-kashiwazaki-seo-next-gen-images) 1.0.3 以降から、WebP・AVIF の変換に ctkimg を使えます。例えば、サーバーの GD が WebP にしか対応していない場合に、AVIF を ctkimg で作成できます。

### レンタルサーバーへの導入例（Linux）

ファイルのアップロードと実行権限の設定ができれば、SSH やターミナルでの操作は必要ありません。ctkimg の ZIP は WordPress プラグインではないので、「プラグインを追加」にはアップロードしません。

1. **ZIP を解凍する。** 上の表で Linux 用を選び、パソコンで解凍します。サーバーに送るのは `ctkimg` というファイルです。
2. **サーバーに置く。** サーバーのファイルマネージャーや SFTP で、`public_html` などの公開フォルダの**外**に `bin` フォルダを作り、`ctkimg` をアップロードします。
3. **実行を許可する。** ファイルの「属性」や「パーミッション」を開きます。PHP がファイルの所有者として動く環境なら、`bin` と `ctkimg` を所有者だけが読み書き・実行できる `700` にします。ほかのユーザーに書き込みを許可しないでください。
4. **場所を指定する。** WordPress 管理画面でプラグインの「設定」→「詳細設定」→「ctkimg の場所」に、サーバー上の絶対パスを入力して保存します。例：`/home/アカウント名/bin/ctkimg`。実際のパスは契約先によって異なります。サイトの URL やパソコン上の保存場所は使えません。
5. **変換を確認する。** 「診断」タブを開き、「ctkimg（外部プログラム）」行の使いたい形式に「○ 利用可」と表示されることを確認します。

[設定と診断の画面写真を見る](https://tsuyoshikashiwazaki.github.io/wp-plugin-kashiwazaki-seo-next-gen-images/ctkimg.html)

変換エンジンが「自動」なら、形式ごとに Imagick → GD → ctkimg の順で使えるものを選びます。ctkimg を優先する場合は「変換エンジン」で「ctkimg（外部プログラム）」を選びます。PNG・GIF を劣化なしの WebP にする場合は、対応する GD または Imagick が必要です。

### 利用できないとき

- **「ctkimg の場所」を編集できない**：プラグインのインストール権限と `wp-config.php` での指定を確認します。
- **ファイルが見つからない、実行できない**：ZIP のまま置いていないか、絶対パス、ファイル名、実行権限、サーバーの OS と CPU を確認します。
- **PHP から起動できない**：プラグインには PHP 7.4 以上、GD、`proc_open`・`proc_get_status`・`proc_terminate`・`proc_close` が必要です。SSH の利用可否と PHP の外部プログラム実行の可否は別です。外部実行が禁止されている環境では、GD または Imagick が対応する形式を使ってください。
- **変換に失敗する**：出力先の書き込み権限とハードリンクの可否、画像の形式・大きさ、サーバーの実行制限を確認します。

## コマンドで変換する

実行ファイルと画像のあるフォルダで、入力ファイル、出力ファイルの順に指定します。入力形式はファイルの中身から、出力形式は拡張子から判定します。

**Linux・macOS**

```sh
./ctkimg photo.jpg photo.avif
./ctkimg --quality 90 logo.png logo.webp
./ctkimg logo.webp logo.jp2
./ctkimg logo.jp2 logo.jxr
./ctkimg logo.jxr restored.png
```

**Windows（PowerShell）**

```powershell
.\ctkimg.exe photo.jpg photo.avif
.\ctkimg.exe --quality 90 logo.png logo.webp
```

`--quality` は 1〜100、既定値は 80 です。同じ値でも形式によって画質やサイズは異なります。PNG は可逆で、この指定を使いません。JPEG 2000 は透明度のある画像、または画質 100 の場合に可逆圧縮します。すべての形式で 100 が画素の完全一致を保証するわけではありません。

パスが `-` で始まる場合は `./ctkimg -- -input.jpg output.webp` のように `--` でオプションを区切ります。`--help` で使い方、`--formats` で対応形式、`--version` でバージョンを表示します。成功時の終了コードは 0 です。失敗時は理由を標準エラーに出力し、0 以外を返します。

## 対応形式

8 ビットの静止画を対象とします。元画像に入っている情報（EXIF・XMP など）は変換後の画像に引き継ぎます（[画像の中の情報の引き継ぎ](#画像の中の情報の引き継ぎ)）。アニメーションや HDR、色変換が必要な画像などは、意図と異なる画像を書き出さないようにエラーとする場合があります。

| 形式 | 読み込み | 書き出し | 主な条件 |
| --- | --- | --- | --- |
| JPEG | ○ | — | グレー、RGB、YCbCr。CMYK、MPO、ICC 付き、自動回転が必要な画像、EXIF で sRGB 以外や未校正を明示した画像は対象外 |
| PNG | ○ | `.png` | 入力は 8 ビット以下。16 ビット、アニメーション、ICC 付き、EXIF の向きが回転なし以外の画像、sRGB と異なる cHRM、cICP・mDCV・cLLI は対象外 |
| WebP | ○ | `.webp` | 可逆・非可逆の静止画を読み込み、非可逆で出力。アニメーション、ICC 付き、EXIF の向きが回転なし以外の画像は対象外 |
| AVIF | ○ | `.avif` | 8 ビット、BT.709 原色、sRGB 伝達関数。色特性未指定、一部の行列係数、HDR、連続画像、回転・切り抜き指定、ICC 付きは対象外 |
| JPEG 2000 | ○ | `.jp2` | JP2 コンテナの 8 ビット符号なし、等解像度の sRGB またはグレー。生の J2K、サブサンプリング、ICC 色変換は対象外 |
| JPEG XR | ○ | `.jxr` | 8 ビットの RGB・RGBA・グレー。浮動小数点、CMYK、複数画像、回転指定、ICC 付きは対象外 |

### 画像の中の情報の引き継ぎ

元画像に入っている情報は、変換後の画像に引き継ぎます。撮影日時、カメラの機種、撮影場所（GPS）、撮影者、著作権表示、説明文などです。画素の内容は、情報の有無で変わりません。

| 元画像に入っている情報 | 変換後の画像 |
| --- | --- |
| EXIF | そのまま格納します |
| XMP | そのまま格納します |
| IPTC（JPEG に入っている旧形式の記録） | 同じ意味の XMP の項目として格納します。XMP に同じ項目がある場合は、XMP の値を残します |
| PNG の文字情報（Title、Author、Description、Copyright、Creation Time、Software、Source、Comment） | 同じ意味の XMP の項目として格納します |

- **撮影場所も引き継ぎます。** 公開したくない場合は、変換の前に元画像から削除してください。
- **向きの値は「回転なし」にそろえます。** 画素を表示どおりの向きで書き出すためです。JPEG・PNG・WebP で、EXIF の向きが回転なし以外の画像は対象外です。
- **JPEG XR に格納できる EXIF は一部です。** 撮影情報（撮影日時・露出・レンズなど）、位置情報、メーカー、機種、ソフトウェア、更新日時、撮影者、著作権表示、画像の説明、評価などを格納します。サムネイル、解像度、JPEG の構造を表す項目は、JPEG XR の形式に格納先がないため引き継ぎません。XMP はそのまま格納します。
- 次の情報は引き継ぎません。JPEG のコメント、複数の区画に分かれた XMP の 2 つ目以降（拡張 XMP）、IPTC のうち XMP に対応する項目がないもの、PNG の文字情報のうち Disclaimer・Warning と独自のキーワードです。PNG の Creation Time は、`2026-11-03` のように年月日で始まる場合に引き継ぎます。ICC プロファイル付きの画像は、これまでどおり対象外です。
- 文字コードの指定がない IPTC は、UTF-8 として読めなければ Latin-1 として読みます。
- 1 つの情報の大きさは 16 MiB までです。JPEG・PNG・WebP で EXIF を読み取れない画像は対象外です。

### ファイルと実行環境の制限

- 入出力はそれぞれ 128 MiB までの通常ファイルです。縦横はそれぞれ 32,768 ピクセル、総画素数は 2,400 万画素が上限です。形式によってはさらに制限があります。
- 変換中は一時ファイルに書き込み、完了後にハードリンクで出力名を作成します。同じ名前への同時出力は 1 件だけが成功します。強制終了や電源断では一時ファイルが残る場合があります。
- 出力先には書き込み権限とハードリンク対応が必要です。Linux では `/proc/self/exe` が必要です。Windows では NTFS を使用してください。単体で作成した画像は実行ユーザーだけが読み書きできるため、別のユーザーで配信する場合はアクセス権を調整してください。
- 変換ごとに子プロセスを起動します。Linux・macOS ではアドレス空間 768 MiB と CPU 時間 60 秒、Windows ではコミット済みメモリ 768 MiB とユーザーモード CPU 時間 60 秒を上限とし、親プロセスは実時間 90 秒で処理を打ち切ります。これは権限を分離する仕組みではありません。同時実行数と権限は呼び出し側で管理してください。

## PHP から呼び出す

PHP 7.4 以上では、`proc_open` に引数の配列を渡してシェルを経由せずに実行できます。次は Linux・macOS の例です。`$binaryPath` には管理者が指定した実行ファイルの絶対パス、`$inputPath` には入力画像、`$newOutputPath` にはまだ存在しない出力先を指定します。

```php
$command = [$binaryPath, '--quality', '80', '--', $inputPath, $newOutputPath];
$process = proc_open($command, [
    0 => ['file', '/dev/null', 'r'],
    1 => ['file', '/dev/null', 'w'],
    2 => ['pipe', 'w'],
], $pipes);
if (!is_resource($process)) {
    throw new RuntimeException('画像変換を起動できませんでした。');
}
$error = stream_get_contents($pipes[2]);
fclose($pipes[2]);
if (proc_close($process) !== 0) {
    throw new RuntimeException('画像変換に失敗しました: ' . trim($error));
}
```

Windows では `ctkimg.exe` を指定し、`/dev/null` を `NUL` に置き換えます。外部から受け取った任意のパスを使わず、実行ファイルと作業用ファイルは公開フォルダの外で管理してください。

## ソースからビルドする

以下は開発者向けです。配布 ZIP を利用する場合には不要です。

### Linux x86_64

Ubuntu 24.04 x86_64 で GNU Make、GCC、Rust 1.75 以降、binutils、dpkg-dev を用意し、ソースのルートで次を実行します。

```sh
bash tools/prepare-codecs.sh
make -j2
./dist/ctkimg --version
make test
```

準備スクリプトは Ubuntu の開発用ファイルと静的ライブラリを `.build/` に用意します。システムへのインストールは行いません。指定のパッケージが main・universe にない場合は、同じバージョンを収録した Ubuntu アーカイブが必要です。共有ライブラリや動的ローダーへの依存が残るとビルドは失敗します。

`make test` には Python 3 と Pillow（WebP・JPEG 2000 対応）が必要です。ffmpeg、JxrDecApp、JxrEncApp、PHP があれば、外部ツールでの読み書きや PHP からの呼び出しも検査します。

### Windows x64・macOS arm64

Ubuntu 24.04 x86_64 からクロスビルドします。GNU Make、CMake 3.28、Ninja、Meson、Python 3 に加えて、以下を `.build/cross-prep/` に用意します。これらのファイルは自動ダウンロードされません。

- `zig/zig`：Zig 0.14.1。付属の `lib/` も一緒に展開します。
- `rust/bin/rustc`：Rust 1.85.1。ホスト用のライブラリと対象 OS の標準ライブラリ（`x86_64-pc-windows-gnu` または `aarch64-apple-darwin`）を同じ `rust/` に配置します。
- `source/`：以下の Ubuntu ソースパッケージを `dpkg-source -x` で展開します。zlib と jxrlib のソースが変更されるため、専用のコピーを使ってください。

| `source/` 内のディレクトリ | ソースパッケージ | バージョン |
| --- | --- | --- |
| `aom` | aom | 3.8.2-2ubuntu0.2 |
| `dav1d` | dav1d | 1.4.1-1build1 |
| `jpeg` | libjpeg-turbo | 2.1.5-2ubuntu2 |
| `jxrlib` | jxrlib | 1.2~git20170615.f752187-5.1ubuntu2 |
| `libavif` | libavif | 1.0.4-1ubuntu3 |
| `libpng` | libpng1.6 | 1.6.43-5ubuntu0.7 |
| `libwebp` | libwebp | 1.3.2-0.4build3 |
| `openjpeg` | openjpeg2 | 2.5.0-2ubuntu0.6 |
| `zlib` | zlib | 1:1.3.dfsg-3.1ubuntu2.3 |

```sh
bash tools/prepare-cross-codecs.sh windows macos
bash tools/build-cross.sh windows
bash tools/build-cross.sh macos
```

片方だけを作る場合は、準備コマンドにも対象 OS だけを指定します。出力先は `.build/port-check/windows/ctkimg.exe` と `.build/port-check/macos/ctkimg` です。

対象 OS で Python 3 と Pillow を用意し、Windows では `python -I tests/portable-smoke.py ctkimg.exe`、macOS では `python3 -I tests/portable-smoke.py ./ctkimg` で検査します。WSL から Windows の実行ファイルを試す場合は `--windows-wsl` を付けます。

## 使用ライブラリとライセンス

画像の読み書きには libjpeg-turbo、libpng、zlib、libwebp、libavif、libaom、dav1d、OpenJPEG、jxrlib を使用しています。著作権表示と利用条件は、各 ZIP の `licenses/` と `THIRD-PARTY-NOTICES.txt` に収録しています。[リポジトリのライセンス資料](licenses/)と[追加の著作権表示・ライセンス原文](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/THIRD-PARTY-NOTICES.txt)は個別に確認できます。これらは各ライブラリの利用条件であり、ctkimg 本体のソースコード全体に適用されるものではありません。

Linux 用実行ファイルは GNU C Library（glibc）を静的にリンクしています。glibc とその利用には [GNU LGPL 2.1](licenses/LGPL-2.1) が適用されます。[対応ソースと再リンク用ファイル](https://github.com/TsuyoshiKashiwazaki/cli-ctkimg/releases/download/v1.0.1/ctkimg-linux-relink.zip)は、ライブラリを変更して再リンクするための開発者向け資料です。通常の画像変換には必要ありません。

This software is based in part on the work of the Independent JPEG Group.
