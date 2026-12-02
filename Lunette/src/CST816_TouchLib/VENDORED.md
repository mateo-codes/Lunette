# CST816_TouchLib — vendored

Third-party code, copied into this project rather than installed through the
Arduino Library Manager. See `LICENSE.md` — it travels with the code, and the
original author's terms still apply.

## Why it lives here

- **The version is pinned to the firmware.** The touch stack is the part with
  the most hardware-specific tuning in it (`Input.h`'s gesture thresholds,
  `TOUCH_SWAP_XY`, the handedness correction in Snake). A library update that
  changed gesture reporting would break those in ways that look like your own
  bug.
- **It is not in the Arduino index**, so CI would otherwise install it from a
  git URL — one more thing that can move or disappear.
- **The build works on a fresh machine** with nothing installed.

`Arduino_GFX_Library` and `NimBLE-Arduino` are deliberately *not* vendored:
both are large, both are indexed, and both can be pinned by version instead.

## What was changed from upstream

Exactly one thing, and it is mechanical:

```
MyObserver.h    #include <CST816_TouchLib.h>  ->  #include "CST816_TouchLib.h"
MyObserver.cpp  #include <CST816_TouchLib.h>  ->  #include "CST816_TouchLib.h"
```

Angle brackets search only the compiler's `-I` paths. Arduino puts the sketch
folder on that list, not `src/CST816_TouchLib/`, so an angle-bracket include of
a sibling header stops resolving the moment the library moves inside the
sketch. Quotes search the including file's own directory first, which is what
every other file in this library already did.

Nothing else was touched. Both edited lines carry a comment pointing here.

## Updating it

There is no automatic path — that is the trade for pinning.

1. Install or download the new version
2. Copy the sources over the top of this folder
3. Re-apply the two include changes above
4. Rebuild and **test touch on hardware**: taps, all four swipes, and long-press

Step 4 is not optional. The gesture recognizer's behaviour is what
`Input.h`'s constants were tuned against, and a regression there presents as
"swipes feel wrong" rather than as a compile error.
