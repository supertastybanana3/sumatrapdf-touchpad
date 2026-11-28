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
- **Pinch to zoom follows your fingers.** While pinching, the pages that are already rendered are only stretched; they are re-rendered once when you lift your fingers. This avoids the shimmer caused by sharp and stretched frames alternating.
- **Stretched pages look right while waiting for a re-render.** They are scaled with `HALFTONE` instead of the default `BLACKONWHITE`, which made text look bold for a moment after zooming out and gave jagged edges when zooming in.
- **Two pages are prerendered ahead and behind** (instead of one) in continuous layouts, so fast flings run into fewer blank pages. This helps with large scanned books.

This applies to the continuous layouts. Single page, facing and book view, and presentation mode keep the original behavior (the touchpad flips pages there). Mouse wheel and touchscreen input are unchanged.

## Install

- **Portable:** download `SumatraPDF-3.6.1-touchpad-64.exe` from the [releases](https://github.com/supertastybanana3/sumatrapdf-touchpad/releases/latest) and run it. Like the portable SumatraPDF, it keeps its settings file next to the exe.
- **Replacing an installed SumatraPDF 3.6.1:** rename the file to `SumatraPDF.exe` and put it in place of the one in the install folder (by default `%LOCALAPPDATA%\SumatraPDF`). Keep a copy of the original. Set `CheckForUpdates = false` with Settings → Advanced Settings..., or an update will replace it.

The exe is not code-signed, so Windows SmartScreen may warn on first run.

## How it works

Touchpad contacts are handed to [DirectManipulation](https://learn.microsoft.com/en-us/windows/win32/directmanipulation/direct-manipulation-portal): on `DM_POINTERHITTEST`, a `PT_TOUCHPAD` pointer is given to a viewport with `DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE`, the viewport is updated once per vertical blank while a manipulation runs, and the changes of the content transform are applied as scroll offsets (or as zoom while pinching). This is the same approach Chromium uses in its `DirectManipulationHelper`.

The code is in `src/Canvas.cpp` (search for `DirectManipulation`), with small changes in `src/DisplayModel.cpp` (prerendering), `src/RenderCache.cpp` (stretch mode) and `src/SumatraPDF.cpp` (attaching to the canvas window). The second commit in this repository contains all the changes; the first one is the unmodified SumatraPDF 3.6.1 source.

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
- ピンチで拡大縮小。指を離したあとに1回だけ描き直すので、ちらつかない
- 描き直しを待つ間の仮の表示で、文字が太ったりギザギザしたりしない
- 連続表示では前後2ページを先に描いておく。自炊した重いスキャン PDF でも白いページが出にくい

連続表示のときだけ効きます。マウスホイールとタッチスクリーンの動きは本家と同じです。

### 使い方

- そのまま使う：[Releases](https://github.com/supertastybanana3/sumatrapdf-touchpad/releases/latest) から `SumatraPDF-3.6.1-touchpad-64.exe` をダウンロードして実行します。設定ファイルは exe と同じフォルダに作られます
- インストール済みの SumatraPDF 3.6.1 を置き換える：名前を `SumatraPDF.exe` に変えて、インストール先（既定は `%LOCALAPPDATA%\SumatraPDF`）の exe と差し替えます。元の exe は残しておいてください。自動更新で上書きされないよう、「設定 → 詳細設定...」で `CheckForUpdates = false` にしてください

署名していないので、初回の起動で Windows の SmartScreen が警告を出すことがあります。
