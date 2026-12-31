# Picture comparison review

These 31 workflows extend the desktop picture session in 72853b2. Use the mode selector and the **Picture tools** menu. Operations use the decoded image snapshots and never write to either source. Display and navigation options do not change the pixel verdict.

## Reference key

- **BC** refers to [Beyond Compare 5 Picture Compare commands](https://www.scootersoftware.com/v5help/commandspix.html).
- **WM** refers to [WinMerge image comparison](https://manual.winmerge.org/en/Compare_images.html).
- **Local** marks LqCompare extensions. See [picture requirements IMG-002 through IMG-009](../../docs/PRD-actions.md) for related product goals. References indicate comparable workflows. The algorithms and interaction details below specify LqCompare behavior.

## Acceptance checks

Use different-sized PNGs for alignment. For review, start with two mostly identical images with a single strong change near the top, several connected weak changes below, an embedded text tag and a transparent area. Use separate copies of the originals for verification.

| ID | Workflow | Reference | Expected result |
| --- | --- | --- | --- |
| PIC-01 | Exchange loaded snapshots | BC | Apply an offset, then swap. The offset reverses and the pictures trade sides without rereading. Reset right-only transforms before swapping. |
| PIC-02 | Rotate to correct orientation | BC | Rotate a landscape right image by 90 degrees. Width and height exchange, and four turns restore the original pixels. |
| PIC-03 | Reflect a mirrored image | BC | Flip the right image about either axis. Matching landmarks and the difference bounds move together. |
| PIC-04 | Normalize dimensions | BC, Local | Scale the right image to both left dimensions with nearest-pixel sampling. Compare a doubled pixel-art copy to the original. |
| PIC-05 | Center unequal images | Local | Center a 64 × 80 right image on an 80 × 64 left image. Check the signed offset (8, -8). |
| PIC-06 | Register by exact displacement | BC, Local | Set a negative X and positive Y shift. Check that the union preserves both extents and that an oversized canvas leaves the current result intact. |
| PIC-07 | Select a distance metric | WM, Local | Compare (16,0,0) to (0,11,0) at tolerance 16. The sum detects the change, the maximum accepts it, and the Qt grayscale values match even at zero. |
| PIC-08 | Compare overlap only | Local | Offset identical images. Enable overlap and verify that missing margins disappear from both the numerator and denominator. |
| PIC-09 | Ignore hidden RGB in transparent pairs | Local | Compare differing hidden colors with both alpha values zero. Verify exclusion, then give one pixel a nonzero alpha and verify it participates. |
| PIC-10 | Sample an RGB exclusion key | Local | Select a left background pixel. Exclude paired locations where either RGB matches the sample. Verify an entirely masked image reports indeterminate equality. |
| PIC-11 | Restrict or exclude a rectangular area | Local | Drag across two changed pixels, including a reverse drag. Compare inside the rectangle, then exclude it. Clear the rule to recover original totals. |
| PIC-12 | Highlight significant changes over the left image | WM | Switch to Highlight. Red overlays track tolerance changes while unchanged content remains visible. |
| PIC-13 | Inspect severity with a heat map | BC, Local | Choose Heat map. Weak differences appear blue and strong differences approach orange. Pixels within tolerance stay black. |
| PIC-14 | Inspect channel bits with RGB XOR | WM | Compare red values 10 and 90. Verify the red channel displays their bitwise XOR even when tolerance accepts that pair. |
| PIC-15 | Reveal images with a moving divider | Local | In Wipe mode move the slider across a landmark. Each side exposes the corresponding aligned original. |
| PIC-16 | Blink aligned snapshots | WM | Switch to Blink, change the interval and verify alternation. Switch back to stop the timer. |
| PIC-17 | Inspect boundaries with a pixel grid | Local | Enable the grid, then cross the 600% zoom threshold. Grid lines appear at pixel boundaries only at high zoom. |
| PIC-18 | Check transparency against a solid backdrop | Local | Put transparent content on white and black backgrounds. Restore the checkerboard and confirm the verdict has stayed constant. |
| PIC-19 | Pan panes independently | Local | At high zoom turn off linked scrolling. Move the left pane and verify that the right stays put. Relink and check the scroll positions. |
| PIC-20 | Fit width for tall images | Local | Narrow one pane and fit width. The narrower pane fits horizontally while the vertical scrollbar remains usable within the zoom limits. |
| PIC-21 | Inspect paired RGBA values | Local | Hover over a transformed image and a missing margin. Verify the canvas coordinates, both sample values and the missing label. |
| PIC-22 | Jump to an exact pixel | Local | Enter zero-based canvas coordinates. The pixel is selected, enlarged and revealed in the viewport. |
| PIC-23 | Magnify a selected area | Local | Drag over a small feature and zoom to the selection. Verify that it fits both panes up to the zoom limit. |
| PIC-24 | Copy a cropped image | BC | Select a rectangle extending beyond the image. Copy a crop and paste into an image editor. Only pixels in that image are copied. A fully missing selection preserves the clipboard. |
| PIC-25 | Prioritize regions by size or strength | Local | Order by largest, then strongest. Check that First and Next follow the list while original IDs stay stable. |
| PIC-26 | Filter small regions from the list | Local | Set a minimum of two pixels. Isolated changes leave the list but remain in the statistics. Set one to restore all indexed entries. |
| PIC-27 | Compare embedded metadata | BC | Use two PNGs with different Author values. Open the snapshot table and hide matching rows. Different tags and properties remain. |
| PIC-28 | Inspect per-channel error statistics | BC, Local | Verify peak and mean absolute RGBA errors over paired, in-scope pixels. Increase tolerance and check that raw error values stay fixed. |
| PIC-29 | Export lossless difference evidence | Local | Save the difference image and the current region as PNG files. Verify original-resolution canvas and cropped dimensions without UI marks. |
| PIC-30 | Export an offline HTML report | BC, Local | Open an exported file offline. Verify escaped source paths, applied rules, counts and three embedded previews. Existing output and source paths are refused. |
| PIC-31 | Export machine-readable region data | Local | Parse the JSON report. Check stable IDs, zero-based bounds, filter-independent totals and the truncation flag for the bounded region index. |

## Nearby alignment and pixel inspection

With two screenshots open, use **Picture tools → Alignment → Auto-align nearby pixels**. The estimate searches up to 12 pixels around the current displacement on each axis and uses the selected alpha and distance rules. Ambiguous offsets and candidates that do not improve the full shared overlap leave the alignment unchanged. Clear any rectangular area rule before moving the image. Enable **Compare only overlapping pixels** separately to omit the newly exposed edges.

The **Region list** menu locates the first actual change and the strongest pixel in the selected component. The inspector reports raw RGBA deltas, the pixel verdict and coordinates on each offset image. The details dialog breaks changed pairs down by RGB, alpha and mixed raw differences. The JSON export includes those totals, both canvas origins and each indexed region's first and peak pixel. F7 and F8 follow the displayed region order and size filter.

## Automated regression

Build [PictureReview.pro](PictureReview.pro) in a separate directory with Qt 5.15.2 MinGW 32-bit and run `bin/tst_picturereview.exe` with `QT_QPA_PLATFORM=offscreen`. Run the original [SpecialPictureTests](../../Code/Tests/SpecialPicture/SpecialPictureTests.pro) as a compatibility check. The numbered checks also cover manual interactions, including the system clipboard and native file picker. The automated suite uses temporary files and direct export calls so that it does not replace clipboard contents or open native file dialogs.
