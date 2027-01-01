# StrawDraw

StrawDraw is a Windows 11 x64 app that redraws an image on a web canvas by controlling the mouse, split into color or brightness layers. It comes as two editions: `StrawDrawLayers.exe` (manual setup with F6/F8/F9) and `StrawDrawAuto.exe` (finds Strawpage's canvas, size slider and color picker by itself). It works with drawing canvases such as Strawpage and MS Paint. Only the first frame of an animated GIF is used.

## Use

1. Open `StrawDrawLayers.exe` or `StrawDrawAuto.exe` and click **Open image…**, or drop an image onto the window. You can also drag an image onto the executable.
2. Adjust the controls on the right. The live preview on the left updates automatically.
   - **Mode:** Outline (default), Fill with horizontal hatching, or Both.
   - **Fill style:** Solid uses a threshold; Shaded (dither) uses Floyd–Steinberg shading. A higher fill threshold fills more of the image. Default: 128.
   - **Edge detail:** default threshold 40. Lower values include fainter edges.
   - **Brush spacing:** chosen automatically from the marker size (see **Marker size and brush spacing**). Check **Manual brush spacing** to set it yourself, 1–100 pixels.
   - **Speed:** Slow, Normal (default), or Fast. Use Slow if the website misses parts of the drawing.
   - **Auto-contrast:** off by default.
3. Choose a pencil or brush and your color in the drawing app.
4. Hover over the corners of the drawing area and press F8 and F9, or click the corresponding buttons and then click each corner.
5. Click **Start (F10)** and take your hand off the mouse during the countdown.

| Key | Action |
| --- | --- |
| F8 | Set the top-left corner at the current cursor position |
| F9 | Set the bottom-right corner at the current cursor position |
| F10 | Start after a 3–2–1 countdown |
| P | Pause or resume |
| Esc | Stop drawing and release the mouse button |

The hotkeys also work while the browser has focus. Once both corners are set, the preview uses that area's shape. The image is centered and scaled to fit without changing its proportions. Transparent areas are treated as white.

If StrawDraw overlaps the drawing area, it moves aside or minimizes before drawing and returns afterward. Moving the mouse more than 100 pixels away from the expected position during drawing stops the program. Closing the window also stops drawing and releases the mouse button. Pausing releases the button; resuming returns the cursor to where it stopped.

**Export preview PNG** saves a copy of the preview wherever you choose.

![StrawDraw window](gui-screenshot.png)

## Build and test

On Linux, install `g++`, `g++-mingw-w64-x86-64` and `binutils-mingw-w64-x86-64`, then run:

```bash
./build.sh
./build.sh --test
./build.sh --test --write-samples
```

The first command builds both statically linked GUI executables, `StrawDrawLayers.exe` and `StrawDrawAuto.exe`. `--test` also compiles and runs the portable image-processing tests on Linux. Add `--write-samples` to refresh the preview images in `samples/`. To regenerate the sample inputs, run `python3 samples/generate.py` with Pillow and NumPy; the cat photo is copied from scikit-image if installed (CC0, Stefan van der Walt).

## Notes

- The program needs no administrator rights and uses no network. It saves its settings to `StrawDraw.ini` next to the executable when drawing starts and when the window closes. On first run, if the new settings file does not exist, the app copies the corresponding previous `CursorDraw*.ini` settings without deleting the old file. If that folder is not writable, the app still works but cannot remember settings. Preview files are written only when you export one.
- Keep the canvas visible and do not scroll or move its window while drawing. Select corners slightly inside the canvas edges so the brush does not spill outside it.
- Outline mode is usually fastest. Dithered photos can contain thousands of separate strokes and take several minutes; a larger brush spacing or a smaller drawing area reduces the time.
- The preview shows the same stroke paths, with an approximate brush width. The actual appearance depends on the drawing app's brush.
- Windows does not allow a normal program to send input to an application running as administrator.
- Image loading and preview writing use stb_image and stb_image_write (license in `vendor/STB-LICENSE.txt`) and the libwebp decoder (license in `vendor/libwebp/COPYING`).

## Image formats

Both programs use the same loader (`src/image_loader.cpp`).

- **Windows:** images are decoded with the Windows Imaging Component (WIC), first frame only, converted to 32-bit RGBA. This covers PNG, JPEG, BMP, GIF, TIFF, ICO, JPEG XR and DDS, plus WebP, HEIC/HEIF, AVIF and JPEG XL when Windows has the matching codec. WebP is built into Windows 11.
- **WebP fallback:** a statically linked libwebp decoder is included, so WebP always works even without the Windows codec.
- **Other fallback:** stb_image handles TGA, PSD, PNM/PPM/PGM/PBM and HDR.
- **EXIF orientation** is applied, so phone photos come out the right way up. If WIC does not report the orientation, it is read from the JPEG or TIFF EXIF data directly.
- The file picker filter is **All images** (png, apng, jpg, jpeg, jpe, jfif, bmp, dib, gif, tif, tiff, ico, cur, webp, heic, heif, hif, avif, avifs, jxl, jxr, wdp, hdp, dds, tga, psd, pnm, ppm, pgm, pbm, hdr, pic) plus **All files**. Drag-and-drop and the command line accept any of these too; the loader decides by content, not by extension.
- If a file cannot be decoded, the error names the format. For HEIC/HEIF it says to install **HEIF Image Extensions** from the Microsoft Store (plus HEVC Video Extensions on some PCs); for AVIF, the **AV1 Video Extension**; for JPEG XL, the **JPEG XL Image Extension**.
- Limits: files up to 128 MB and images up to 64 megapixels. Transparent pixels are drawn over white. Animated images use the first frame.
- On Linux (tests only) the loader uses libwebp plus stb_image, so TIFF, ICO, JPEG XR, DDS, HEIC and AVIF are Windows-only.

## Marker size and brush spacing

Strawpage's size slider is `.canvSizing input[type=range]`, and its value is the canvas `lineWidth` in canvas pixels. On April's Strawpage the slider runs from **2 to 12 in steps of 2** (2, 4, 6, 8, 10, 12), and the canvas scale is **1.000**. These are the defaults.

- **Marker range:** Min (2), Max (12) and Step (2), saved in the .ini. Size choices only offer values on this grid, and sizes are snapped to it.
- **Canvas scale:** canvas pixels per screen pixel, default 1.0. On-screen brush diameter = marker size / canvas scale. The window shows it, for example "size 8 → 8 screen px".
- **Brush spacing** is automatic by default. In StrawDrawLayers and StrawDrawAuto it is about 0.55 × the on-screen diameter (size 4 gives 2 px, size 10 gives 6 px). StrawDraw, the single-color edition, still uses about 0.8 × the diameter. Manual spacing lets you set it yourself.
- In StrawDrawLayers the marker size can be set per layer when **Set marker size per layer** is on. Defaults: outline size 4, fill size 10. Both layered editions set the size by clicking the slider, pressing Home, and pressing Right once per step. StrawDrawAuto then reads the value back without changing it and records the result in `StrawDrawAuto-size.txt`. StrawDrawLayers writes its keyboard changes to `StrawDrawLayers-size.txt`.
- In StrawDraw there is one **Marker size** (default 4) and a **Canvas scale** field. Min, max and step can be changed in `StrawDraw.ini` (`MarkerMin`, `MarkerMax`, `MarkerStep`).

To read the real values, open the Strawpage canvas in the browser, press F12, go to **Console**, and run:

```js
s=document.querySelector('.canvSizing input[type=range]');c=s.closest('body').querySelector('canvas');[s.min,s.max,s.step,s.value,(c.width/c.getBoundingClientRect().width).toFixed(3)]
```

This prints min, max, step, the current value and the canvas scale.

## StrawDraw Layers

`StrawDrawLayers.exe` shares the core, loader and safety behaviour with `StrawDrawAuto.exe`. It saves settings to `StrawDrawLayers.ini`.

- **Layer by:** **Color (auto)** (default) splits the image into 2–16 colours (default 6) with median cut and k-means in Lab. **Brightness ranges** splits the grayscale image into tonal bands, lightest first.
  - Band count 2–8 creates evenly spaced bands. **Add band** splits the widest band; **Remove band** removes the selected band and merges its range into its neighbour.
  - Select a band in the list to see its **From**/**To** (0–255), edit them and click **Set range**.
  - Each band is a layer. Its swatch is the average original colour of the pixels in that band, and **Use layer colors** uses that colour. Pixels outside every band join the nearest band.
  - The band setup is saved in the .ini (`LayerBy`, `BandCount`, `Bands`).
- Near-white areas are treated as background and left unchecked by default.
- The layer list shows a checkbox, swatch, RGB, hex, pixel share, stroke count, marker size and strokes per size. **All**/**None** and **Move up**/**Move down** work in both modes. Checked layers are drawn from the largest area to the smallest.
- **Overlap** expands each layer's fill into neighbouring layers so the seams are covered. Auto (default) is half the marker diameter in screen pixels; with adaptive sizes it is half the smallest selected marker. Off disables it, or choose a fixed number of pixels.
- **Fill background** is off by default. When on, the first checked layer (the largest) fills the whole drawing area with solid scanlines before the other layers.
- **Sizes** controls adaptive fill: **Auto (12/6/2)** by default, all marker sizes, single size, or a custom list such as 12, 8, 4, 2. Large markers fill the interior and smaller markers fill what remains; outlines keep their own size. StrawDrawAuto uses adaptive fill automatically when the slider is detected or calibrated. StrawDrawLayers uses it when **Set marker size per layer** is enabled and the slider is calibrated. Without slider sizing, dithered fills, or when a layer has its own marker size, a single size is used.
- The preview shows the checked layers, or only the selected layer, in their real colours.
- **Color mode:** Single color, Use layer colors (sets Strawpage's colour picker automatically), or Pause between layers (shows and copies the hex/RGB, resume with F10 or Resume).
- **Color picker setup:** choose a spot, hover it and press F6, or use Guided setup. Includes the two ends of the size slider. **Test red** checks the colour setup.
- All safety behaviour is kept: countdown, pause, Esc stop, mouse failsafe, releasing the mouse button on abort, and stopping if the active window changes during picker automation.

![StrawDraw Layers window](layers-screenshot.png)

## StrawDraw Auto

`StrawDrawAuto.exe` has every feature of StrawDraw Layers and adds auto-detection of Strawpage's controls through Windows UI Automation (UIA). It saves its settings to `StrawDrawAuto.ini`. Everything stays local: UIA only reads the browser's accessibility tree and the program clicks and types like the layers edition. There is no network access and nothing is injected into the browser.

**Use**

1. Open an image as usual.
2. Click **Auto-detect**. The status says "Click into the Strawpage tab, detecting in 3...". Click into the Strawpage tab during the countdown. Alternatively, focus the browser and press **F7**. Supported browsers: Chrome, Edge, Brave, Opera, Firefox.
3. Check the **Detected** panel: each item shows a check or cross and its screen rectangle: canvas, size slider (with min/max/step), color wheel, and the R, G, B boxes. **Show detected** draws colored outlines on screen for about 2.5 seconds (red = canvas inset, blue = slider, orange = wheel, green = R/G/B).
4. Anything not found can still be set manually with F6 (picker spots), F8 and F9 (corners), exactly as in the layers edition.
5. Press Start. If **Re-detect before Start** is checked, detection runs again before drawing. Otherwise, if the browser window moved or resized since detection, detection is re-run automatically.

**What is detected**

- **Canvas:** a canvas-like element (a `<canvas>`, or an Image/Custom/Group control of reasonable size) close to the toolbox that holds the size slider. The drawing area is the canvas rectangle inset by **Canvas inset** pixels (default 4).
- **Size slider:** a horizontal slider. Its RangeValue minimum, maximum and small change fill Marker range Min/Max/Step. The track ends are the slider rectangle inset by about half its height (the thumb radius). If the slider's value is settable, sizes are set directly through UIA; otherwise the program drags the slider as before.
- **Color wheel:** an element near the slider whose name, id or class mentions color, canvCol, colour or picker; otherwise the nearest small square clickable element to the right of the slider. The panel marks the second case as low confidence.
- **R, G, B boxes:** if **Find R/G/B** is checked, detection clicks the wheel to open the picker, looks for edits labeled R, G and B (by name or by a neighbouring "R"/"G"/"B" text), and closes the picker the configured way. If the picker shows hex or HSL, the status says so and detection tries the format toggle once. If the boxes accept ValuePattern, colors are set directly; otherwise it falls back to click and type.

If the browser exposes almost no elements, the status says accessibility may need enabling (chrome://accessibility). Chromium builds its accessibility tree lazily, so detection retries several times with short waits.

Every detection writes **StrawDrawAuto-detect.txt** next to StrawDrawAuto.exe, listing the chosen controls and the accessibility elements found in the browser (up to 5,000 lines). **Open detection log** opens this file, and the Detected panel shows its location.

The last detection is saved in the .ini under `[Detection]`. The browser window itself is not remembered between runs, so run Auto-detect again after restarting.

**Focus fix:** like the layers edition, before drawing, after a pause, and before Test red, the program brings the browser window to the front if its own window is still active, so "Use layer colors" does not stop with "The active window changed".
