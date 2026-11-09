# Home idle animation (WIP, not integrated)

Goal: the Deck Home Operator does a short gesture now and then, then rests,
and stops after 16 s to save battery (e-ink keeps the last frame for free).

## What the code in this commit does (simulator-tested, not on device)

`HomeActivity::updateIdleFrame()` swaps the pose every 4 s for 16 s after Home
opens or after any button press, then rests. The pose is picked at random from
`kHomePoses` in `DeckTheme.cpp`: `poses/home_look.png`, `home_turn.png` and
`home_legs.png`. Those three are AI redraws spliced onto `home.png`; the owner
found them weird (artifacts, extra parts), so **replace them**.

## Requested next behavior (not coded yet)

Each gesture is short and returns to the rest pose:
- look up: about 2 s, then rest
- page turn (hand and arm turning the page): about 1 s, then rest
- leg swing: two light swing frames, then neutral

Plan: the theme gives a list of (pose, ms) steps per gesture; Home plays one
random gesture at 4, 8 and 12 s, then stops at 16 s.

## Two candidate frame sets (`frames.png` shows both as sequences)

- `pixel/`: made from `home.png` by moving its own pixels (`pixel_frames.py`):
  blink and a two-frame leg sway. Clean, keeps the current art. No look-up or
  page turn, since those can't be made by moving existing pixels.
- `ai/`: one xAI sprite sheet (`sheet.png`, made from `sheet_input.png` with
  `xai_edit.py`, needs `XAI_API_KEY`), panels cut out and aligned: `rest`,
  `look`, `turn`, `swing`. Consistent with each other, but `rest` replaces the
  current Home pose with a redraw.

Pick a set, then build sprites with `../build.sh` (add entries, e.g. `:x270`
for pixel frames, `:x272` for the AI panels, which have a 2 px margin).
