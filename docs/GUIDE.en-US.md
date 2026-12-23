# STL Quick View User Guide

STL Quick View is a native x64 viewer for 3D models on Windows 10 (version 1607 or later) and Windows 11. It opens STL, 3MF, OBJ and PLY files, and adds model previews and thumbnails to File Explorer.

The app and the installer are available in English and Traditional Chinese. The language follows your Windows display language. To change it, open **Settings** and pick a language under **General**.

Download the Windows x64 MSI from [GitHub Releases](https://github.com/LamyFlu/STLQuickView/releases/latest) and double-click it to install.

![STL Quick View with a two-color 3MF model](images/viewer-dark.png)

## Opening models

Start **STL Quick View** from the Start menu. Then drag a model file into the window, or press `Ctrl+O` to choose one. If you built the app yourself, you can run `dist\StlQuickView.exe` directly.

Supported formats:

- **STL** (ASCII and binary). If an ASCII file has several `solid` blocks, each one is listed as its own object.
- **3MF**. Components, build item transforms and the multi-file layout used by Bambu Studio and PrusaSlicer (the production extension) are supported. Object names come from the file or from Bambu's settings. Sizes use the unit stated in the file.
- **OBJ**. Polygon faces are split into triangles, and `o` and `g` groups are listed as objects. OBJ files are normally Y-up; they are turned Z-up on load to match STL.
- **PLY** (ASCII and binary).

When a file has several objects, they are listed on the left. Click an object to view it on its own; the view, grid and axes follow it. Click **Show all** to see the whole model again. The status bar shows the triangle count and size of what is selected.

## Colors

- If a model has color information, a note appears at the top left. Click **Load colors** to show the colors. Colors are read only when you ask for them, so files open faster.
- To load colors automatically, open **Settings** and tick the formats under **Load colors automatically when opening** (3MF, STL, OBJ, PLY).
- The File Explorer preview pane shows colors by default. To show plain silver-grey models instead, untick **Show model colors in the File Explorer preview pane** in the same group. The change applies the next time you select a file.
- Supported 3MF colors: display colors of standard base materials, vertex color groups, and filament assignments and painting from Bambu Studio and OrcaSlicer (`paint_color`) and PrusaSlicer (`mmu_segmentation`). When paint splits one triangle into several colors, the color covering the most area is used. Textures and transparent materials are shown with their plain surface color.
- A 3MF file that contains G-code is marked as sliced. If the package also includes the model, you can still view it. A package with only G-code shows a note instead.

## Moving around

| Action | How |
| --- | --- |
| Rotate | Left-drag (you can turn freely over the top and bottom) |
| Pan | Right-drag or middle-drag |
| Zoom | Scroll wheel |
| Change view | Click a face of the view cube at the top right, or right-click the cube and pick one of six views |
| Reset view | **Reset view**, `Home`, or double-click the model |
| Axes / grid / perspective | `A` / `G` / `P` |

- The default view is a Cura-like perspective view (about 30°). Zooming moves the camera toward the model; near the model's bounding box it narrows the view instead, so the camera never goes inside the model. Untick **Perspective view** in Settings or press `P` for an orthographic view. The choice is remembered.
- The axes are drawn at the file's origin. When the origin is far from the model, they are drawn at a corner of the model's bounding box.
- The status bar shows the triangle count, the X × Y × Z size and the grid spacing.

## Settings

Click **Settings** to open the settings window. It has four groups: **Display**, **Appearance**, **Load colors automatically when opening** and **General**. Changes apply right away and are saved for your Windows user account.

- **Display**: axes (`A`), floor grid (`G`), perspective view (`P`) and units. STL, OBJ and PLY files don't state a unit, so mm is assumed; you can choose cm, m, in or no unit. 3MF files state their unit, and that unit is used. The grid spacing follows the unit: 1, 2 and 5 steps for metric, and fractions from 1/64 to 1/2 inch plus 1, 2, 3, 6 and 12 inches for imperial, with heavier lines at whole inches or feet.
- **Appearance**: the theme, the custom background and the model color (light grey by default). **Reset colors** restores the default model color and custom background.
- **General**: language and renderer.

### Themes

There are four themes: **Automatic (follow Windows)**, **Dark**, **Light** and **Custom**. The default is Automatic, which follows the Windows app mode and switches as soon as Windows does. If the Windows setting can't be read, Dark is used.

Picking a custom background switches to Custom, and the title bar and status bar turn dark or light to suit it. Changing the theme only changes the background and the interface; the model color never changes.

Black and very dark models are shown slightly lighter, and Direct3D 11 adds a faint rim light at their edges so their shape stays visible. The colors in the file are not changed.

![Light theme with the object list](images/viewer-light.png)

### Renderer

Direct3D 11 with 8x multisample anti-aliasing is used by default, with OpenGL as the fallback. Without hardware acceleration for either, the app falls back to Direct3D software rendering (WARP), then software OpenGL, then CPU rendering. In **Settings → Renderer** you can choose Direct3D 11 or OpenGL; the graphics card in use is shown below it, and the status bar shows the current renderer.

On laptops with two graphics cards, the app asks for the dedicated GPU (Direct3D through DXGI, OpenGL through the NVIDIA Optimus and AMD switchable graphics settings). When installed with **Only me**, the MSI also sets the app to high performance in Windows graphics settings for your account.

## Installing

Run `StlQuickView-<version>-win-x64.msi` (for example `StlQuickView-2.1.0-win-x64.msi`). The first page lets you choose English or Chinese for the installer. It turns on File Explorer previews and thumbnails, registers the STL icon and adds a Start menu shortcut.

On first install, choose who to install for:

- **Only me** (default): no administrator rights needed. The default location is `%LOCALAPPDATA%\STL Quick View`.
- **All users of this PC**: Windows asks for administrator rights. The default location is `C:\Program Files\STL Quick View`, and the viewer, previews and thumbnails work for every user. The 3MF preview and thumbnail replace the settings of the built-in Windows 3D Viewer and are restored when you uninstall; settings from other apps are kept. From the command line: `msiexec /i StlQuickView-2.1.0-win-x64.msi ALLUSERS=1`.

A newer MSI installs over an older or the same version and keeps the original choice and location. An older version can't be installed over a newer one. To switch from **Only me** to **All users**, uninstall first.

Programs that use the app's files are closed automatically while installing, updating or uninstalling, so you rarely need to restart: open viewers, the preview host of the File Explorer preview pane (prevhost.exe) and the thumbnail COM Surrogate (dllhost.exe). File Explorer itself is not closed.

The finish page has an **Open default apps settings** button. To open STL files with a double-click and show the STL icon, open Windows **Settings → Apps → Default apps**, search for `.stl` and choose **STL Quick View**.

### ZIP version

If you use the ZIP version, open PowerShell in the unzipped folder and run:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Setup.ps1
```

Add `-Thumbnails` to turn on thumbnails, or `-Uninstall` to remove it. If you used `Setup.ps1` before, run it with `-Uninstall` before installing the MSI.

## File Explorer previews and thumbnails

![File Explorer thumbnails and preview pane](images/explorer-preview.png)

Press `Alt+P` in File Explorer to open the preview pane. Select an STL, 3MF, OBJ or PLY file to see the model from above at an angle, with its X × Y × Z size below. The preview background follows the app's theme, and the model is shown with the colors in the file; parts without colors are silver-grey. You can turn the colors off in Settings. Thumbnails are not affected by that setting. Colors that an OBJ file keeps in a separate `.mtl` file can't be shown in the preview pane; open the file in the app to see them.

- Previews and thumbnails read files up to 64 MiB. Open bigger models in the app. Files over 128 MiB or 2 million triangles show the triangle count and an estimate of the memory needed first; click **Load anyway** to open them, up to 2 GiB or 30 million triangles.
- In **Medium icons** view or larger, STL, OBJ and PLY files show a transparent silver-grey thumbnail.
- 3MF files show the picture stored in the file: the first plate picture from Bambu Studio or OrcaSlicer, the package thumbnail used by PrusaSlicer, Cura and others, or `Metadata/thumbnail.png`. Without a picture, the model itself is drawn like an STL.
- Small views such as **Details** and **List** usually still show the file icon. Old thumbnails made before installing may stay in the cache; clear them with **Disk Cleanup** by ticking **Thumbnails**.

## Uninstalling

Uninstall the MSI version in Windows **Settings → Apps → Installed apps**. For the ZIP version, run `Setup.ps1 -Uninstall`. If STL Quick View is your default app, choose another app in Windows Settings first.

## Building

Install Visual Studio C++ Build Tools and the Windows 10 or 11 SDK, then run `.\build.ps1` in the source folder. The output goes to `dist`. The shaders (`shaders.hlsl`) are compiled with the SDK's `fxc` during the build and embedded in the program.

To build the MSI, install WiX Toolset 7 and the matching `WixToolset.UI.wixext`, then run `.\build-msi.ps1`. The version number lives only in the `VERSION` file.

## License

This project uses the [MIT License](../LICENSE). Third-party licenses are listed in [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md).
