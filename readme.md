# SumatraPDF Touchpad: smooth touchpad scrolling for SumatraPDF

**SumatraPDF with smooth, browser-like scrolling on Windows Precision Touchpads.** Two-finger scrolling follows your fingers 1:1, a flick keeps the page gliding with inertia (kinetic scrolling), and pinch-to-zoom follows your fingers. Everything else is the lightweight SumatraPDF reader for PDF, EPUB, MOBI, CBZ, CBR, FB2, CHM, XPS and DjVu on Windows.

**[Download the latest release](https://github.com/supertastybanana3/sumatrapdf-touchpad/releases/latest)** (64-bit Windows, based on SumatraPDF 3.6.1)

タッチパッドで「ヌルヌル」スクロールできる SumatraPDF です。Windows 用の軽い PDF ビューア・リーダーの SumatraPDF を改造して、2本指スクロールが指に付いてくる・払うと慣性で流れる（慣性スクロール）・ピンチで拡大縮小できるようにしました。日本語の説明は[下](#日本語)にあります。

This project is not affiliated with the SumatraPDF project.

## Why

Stock SumatraPDF receives touchpad input as mouse-wheel messages, so two-finger scrolling moves in 16px steps, never glides after a flick, and pinch zoom jumps. This has been requested upstream many times ([#606](https://github.com/sumatrapdfreader/sumatrapdf/issues/606), [#2149](https://github.com/sumatrapdfreader/sumatrapdf/issues/2149), [#2267](https://github.com/sumatrapdfreader/sumatrapdf/issues/2267), [#248](https://github.com/sumatrapdfreader/sumatrapdf/issues/248)). This version handles the touchpad the way Chrome and Edge do.

## What is different

- **Two-finger scrolling follows your fingers 1:1**, instead of moving in 16px line steps.
- **Flick to scroll with inertia.** Lift your fingers mid-swipe and the document keeps gliding and slows down.
- **Pinch to zoom follows your fingers at the display's frame rate.** Like on iOS, while pinching only a snapshot of the window is stretched, which takes a few milliseconds per frame; re-zooming the document itself took 10 to 25 ms per step in our measurements, more than one frame at 60 Hz. When you zoom out, the pages that come into view are drawn at their new positions from whatever bitmaps of them are cached. The document is re-zoomed for real when you pause, when the snapshot is stretched too far, and when you lift your fingers.
- **Pinching past the edges springs back, like on iOS.** The point under your fingers stays under your fingers, even where SumatraPDF would center a page that is narrower than the window, stop at the end of the document, or stop at the zoom limits (past the limits, with growing resistance). When you lift your fingers, the page animates back to where SumatraPDF puts it, instead of jumping there in the middle of the gesture.
  If you prefer the page to always stay where SumatraPDF lays it out (centered, never past the end of the document or the zoom limits), set `TouchpadPinchOvershoot = false` with Settings → Advanced Settings...; pinch zoom then stays just as smooth.
- **Stretched pages look right while waiting for a re-render.** They are scaled with `HALFTONE` instead of the default `BLACKONWHITE`, which made text look bold for a moment after zooming out and gave jagged edges when zooming in.
- **Two pages are prerendered ahead and behind** (instead of one) in continuous layouts, so fast flings run into fewer blank pages. This helps with large scanned books.

This applies to the continuous layouts. Single page, facing and book view, and presentation mode keep the original behavior (the touchpad flips pages there). Mouse wheel and touchscreen input are unchanged.

## Install

- **Portable:** download `SumatraPDF-3.6.1-touchpad-64.exe` from the [releases](https://github.com/supertastybanana3/sumatrapdf-touchpad/releases/latest) and run it. Like the portable SumatraPDF, it keeps its settings file next to the exe.
- **Replacing an installed SumatraPDF 3.6.1:** rename the file to `SumatraPDF.exe` and put it in place of the one in the install folder (by default `%LOCALAPPDATA%\SumatraPDF`). Keep a copy of the original. Set `CheckForUpdates = false` with Settings → Advanced Settings..., or an update will replace it.

The exe is not code-signed, so Windows SmartScreen may warn on first run.

## How it works

Touchpad contacts are handed to [DirectManipulation](https://learn.microsoft.com/en-us/windows/win32/directmanipulation/direct-manipulation-portal): on `DM_POINTERHITTEST`, a `PT_TOUCHPAD` pointer is given to a viewport with `DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE`, the viewport is updated once per vertical blank while a manipulation runs, and the changes of the content transform are applied as scroll offsets (or as zoom while pinching). This is the same approach Chromium uses in its `DirectManipulationHelper`.

While pinching, `DManipPaintVisual()` paints a stretched snapshot of the last real frame instead of the document, and `RenderCache::PaintStalePage()` fills in the pages around it when zooming out. During a pinch, `DisplayModel::pinchZooming` limits rendering to pages that have no bitmap at all.

The code is in `src/Canvas.cpp` (search for `DManip`), with smaller changes in `src/DisplayModel.cpp` (prerendering), `src/RenderCache.cpp` (stretch mode, stale pages, rendering while pinching) and `src/SumatraPDF.cpp` (attaching to the canvas window).

To debug, create an empty file named `dmanip-debug` next to `SumatraPDF.exe`; DirectManipulation events and timings are then logged to `dmanip_log.txt` in the same folder. The first commit in this repository is the unmodified SumatraPDF 3.6.1 source; the later commits contain all the changes.

`SumatraPDF.exe -bench <file> <pages>` renders at zoom 1.0 by default; set the environment variable `SUMATRA_BENCH_ZOOM` to benchmark another zoom.

## Building

With Visual Studio 2022:

```
msbuild vs2022\SumatraPDF.sln /t:SumatraPDF /p:Configuration=Release /p:Platform=x64 /m
```

The result is `out\rel64\SumatraPDF.exe`. Only the 64-bit Release build has been tested, on Windows 11 with a Precision Touchpad.

## License and credits

SumatraPDF is written by Krzysztof Kowalczyk and contributors: https://github.com/sumatrapdfreader/sumatrapdf. This repository is based on its 3.6.1 release (tag `3.6.1rel`, commit `16c59fd`). The original README is in [readme-upstream.md](readme-upstream.md).

The license is the same as SumatraPDF: GPLv3 ([COPYING](COPYING)), with some code under BSD ([COPYING.BSD](COPYING.BSD)).

## 日本語

Windows 用の軽い PDF ビューア SumatraPDF 3.6.1 を改造して、高精度タッチパッドでのスクロールと拡大縮小を、Chrome や Edge と同じような感触にしたものです。SumatraPDF 本家とは関係ありません。

- 2本指のスクロールが指に1:1で付いてくる（本家は16pxずつ進む）
- 払うと慣性で流れて、だんだん止まる（慣性スクロール）
- ピンチで拡大縮小。iOS と同じく、ピンチ中は画面の絵を伸び縮みさせるだけなので、画面のコマ数どおりに滑らかに付いてくる。縮めたときに見えてくるページも、残っている絵で描く。指を止めたり離したりすると、くっきり描き直す
- 端で行き過ぎて戻る。ピンチ中は、ページの真ん中寄せ・文書の端・拡大縮小の限界を越えても指に付いてきて（限界の外は抵抗つき）、指を離すと本来の位置へアニメーションで戻る。ページを常に本家どおりの位置（真ん中寄せ・端で止まる）に保ちたいときは、「設定 → 詳細設定...」で `TouchpadPinchOvershoot = false` にする。その場合も、ピンチの滑らかさは変わらない
- 描き直しを待つ間の仮の表示で、文字が太ったりギザギザしたりしない
- 連続表示では前後2ページを先に描いておく。自炊した重いスキャン PDF でも白いページが出にくい

連続表示のときだけ効きます。マウスホイールとタッチスクリーンの動きは本家と同じです。

### 使い方

- そのまま使う：[Releases](https://github.com/supertastybanana3/sumatrapdf-touchpad/releases/latest) から `SumatraPDF-3.6.1-touchpad-64.exe` をダウンロードして実行します。設定ファイルは exe と同じフォルダに作られます
- インストール済みの SumatraPDF 3.6.1 を置き換える：名前を `SumatraPDF.exe` に変えて、インストール先（既定は `%LOCALAPPDATA%\SumatraPDF`）の exe と差し替えます。元の exe は残しておいてください。自動更新で上書きされないよう、「設定 → 詳細設定...」で `CheckForUpdates = false` にしてください

署名していないので、初回の起動で Windows の SmartScreen が警告を出すことがあります。
