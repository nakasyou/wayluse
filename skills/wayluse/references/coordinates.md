# Screenshot-based clicking and coordinate systems

Coordinate clicking is the fallback for targets outside the accessibility tree: browser chrome (omnibox, toolbar, `chrome://` pages), native dialogs, canvas-drawn apps. Prefer `@ref` clicks whenever a snapshot covers the target — bounding boxes are exact, coordinates are not.

## The coordinate chain

Three coordinate spaces are involved in screenshot-based clicking:

```
wayluse click X Y        = window logical pixels
shot PNG pixels          = window logical pixels (identical space)
what the model perceives = the image AFTER the image-reading tool downscales it
```

`shot` output matches the window's logical coordinates exactly, so PNG pixel (x, y) is a valid `click` coordinate with no conversion. The mismatch appears in the last step: image-reading tools typically downscale before the image reaches the model.

## Find the scale factor before converting

Never assume you perceive the image at native resolution. Look for the scale metadata the reading tool reports, for example:

```
Original image: 1920x1160 px. Sent: 1344x812 px.
```

Convert positions estimated in the perceived image back to click coordinates:

```
click_x = perceived_x * (original_width / sent_width)
click_y = perceived_y * (original_height / sent_height)
```

Typical harness behaviors:

- Default reads may downscale (for example to 70% of the original).
- Even a "full resolution" request is often capped by the model's input limit (a long edge of 1568 px is a common cap).
- Some environments disclose neither step. If the scale factor is unknown, coordinate conversion is impossible — treat the click as a guess and verify the result.

A mismatch produces silent systematic error: every click lands short toward the top-left, with no error anywhere. If clicks consistently miss in one direction, suspect an unaccounted scale factor before suspecting the estimate.

## Vision coordinate estimates are approximate

Models do not read out pixel coordinates; they translate a relative positional impression into numbers. Expect errors of tens of pixels, worse on small or low-contrast targets. GUI-grounding benchmarks (ScreenSpot-Pro) show even strong models missing small targets frequently. Consequences:

- Large targets (omnibox, buttons over 100 px wide) tolerate sloppy estimates. Center your aim.
- Small targets (toggles, checkboxes, icons under 40 px) need iteration: click, re-shoot, compare, adjust.
- Always measure from a fresh screenshot. Windows resize (a scrollbar or infobar appearing changes the height), and coordinates measured from a stale image are wrong even if the estimate itself is perfect.
- After navigation or input, wait a moment before shooting — the first capture can race the repaint.

## Verify with crop-zoom

State changes on small elements (a toggle flipping, a checkbox filling) are hard to judge in a downscaled full-window shot. Crop the region at native resolution and enlarge it before reading:

```sh
magick /tmp/wayluse-window.png -crop 200x110+1095+475 +repage -resize 300% /tmp/zoom.png
```

The crop geometry uses the original PNG's pixel space. Read the zoomed file and compare the element against its previous state. This crop-and-zoom loop mirrors what GUI-grounding research (ScreenSeekeR, ReGround) shows is the reliable way to hit and verify small targets.

## Workflow summary

1. `wayluse shot SEL /tmp/shot.png` — capture.
2. Read the PNG. Note `Original` vs `Sent` dimensions; compute the scale ratio.
3. Estimate the target center in the perceived image, convert to PNG pixels with the ratio.
4. `wayluse click SEL X Y` — click.
5. Re-shoot and verify. For small targets, crop-zoom the region first.
6. Missed? Measure the offset in the new screenshot and adjust. Do not repeat the same coordinates blindly.

For text entry after a click, use `wayluse type SEL 'text'` and `wayluse key SEL enter` — or, when the unified AX layer covers the target, `type - 'text'` / `key - Enter` against the focused element.
