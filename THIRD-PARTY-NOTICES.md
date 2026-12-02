# Third-party notices

Lunette is licensed under the Apache License 2.0 (see [LICENSE](LICENSE)). It
bundles and links the components below, each under its own terms. Those terms
still apply, and this file travels with any redistribution — source or compiled
binary.

Compiled firmware contains code from every entry marked **in the binary**, so
distributing a `.bin` distributes them too — and at least one of these licenses
(the BSD one below) requires this file to travel with a binary, not only with
source.

Every entry was verified against the copy actually installed on the build
machine, not from a summary. Where a component ships no license file, the entry
quotes the notice from its own source.

---

## Lua 5.4.7 — MIT — *in the binary*

Copyright © 1994–2024 Lua.org, PUC-Rio.

Not committed to this repository: `tools/vendor_lua.sh` fetches it from
<https://www.lua.org/ftp/> into `Lunette/src/lua/`, which is gitignored. It is
compiled into the firmware, so the notice below is required when distributing a
build. One change is made to the upstream source — `LUA_32BITS` is set to 1 in
`luaconf.h`; see `tools/vendor_lua.sh` for why.

```
Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

## CodeMirror 6 and its dependencies — MIT — *in the binary* (when `WEB_EDIT` and `WEB_EDITOR` are 1)

The dev server's code editor. `tools/build_editor.sh` bundles these packages
(exact versions in `Lunette/tools/editor/package-lock.json`) into
`Lunette/EditorBundle.h`. The bundle is compiled into the firmware and sent to
your browser by the watch:

- `@codemirror/autocomplete`, `commands`, `language`, `legacy-modes`, `search`,
  `state`, `view`: Copyright (C) 2018-2021 by Marijn Haverbeke and others
- `@lezer/common`, `@lezer/highlight`: Copyright (C) 2018 by Marijn Haverbeke and others
- `@marijn/find-cluster-break`: Copyright (C) 2024 by Marijn Haverbeke
- `crelt`: Copyright (C) 2020 by Marijn Haverbeke
- `style-mod`: Copyright (C) 2018 by Marijn Haverbeke and others
- `w3c-keyname`: Copyright (C) 2016 by Marijn Haverbeke and others

Each package's own LICENSE file is also copied, word for word, into a comment
at the top of the bundle (`tools/editor/build.mjs` does this), so the notices
travel with every copy the watch serves. All of them are the standard MIT text:

```
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

esbuild, used only to build the bundle, is not in it.

## CST816_TouchLib — The Unlicense (public domain) — *in the binary, and in this repo*

Vendored at `Lunette/src/CST816_TouchLib/`, and therefore redistributed as
source. Full text at `Lunette/src/CST816_TouchLib/LICENSE.md`; the reason it is
vendored rather than installed, and the single mechanical change made to it, are
in `Lunette/src/CST816_TouchLib/VENDORED.md`.

```
This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or
distribute this software, either in source code form or as a compiled
binary, for any purpose, commercial or non-commercial, and by any
means.

In jurisdictions that recognize copyright laws, the author or authors
of this software dedicate any and all copyright interest in the
software to the public domain.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR
OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <https://unlicense.org>
```

The Unlicense imposes no conditions, so this entry is courtesy rather than
obligation — but the author's dedication is worth carrying.

## NimBLE-Arduino — Apache-2.0 — *in the binary*

Installed from the Arduino Library Manager, not committed here. Compiled into the
firmware. Licensed under the Apache License 2.0 — the same license as this
project, so its full text is the one in [LICENSE](LICENSE).

Verified against the installed copy at
`~/Documents/Arduino/libraries/NimBLE-Arduino/LICENSE`.

## GFX Library for Arduino (Arduino_GFX) — BSD — *in the binary*

Copyright © 2012 Adafruit Industries. All rights reserved.

Installed from the Arduino Library Manager, not committed here. Compiled into the
firmware. The library descends from Adafruit_GFX and carries Adafruit's BSD
license, verified against the installed copy at
`~/Documents/Arduino/libraries/GFX_Library_for_Arduino/license.txt`.

Its binary-redistribution condition is the operative one for this project:

> Redistributions in binary form must reproduce the above copyright notice, this
> list of conditions and the following disclaimer in the documentation and/or
> other materials provided with the distribution.

This file is that reproduction. **It must ship with any distributed `.bin`**, not
only with the source.

## Arduino core for ESP32, version 3.3.2 — LGPL-2.1-or-later — *in the binary*

Copyright © 2005–2013 Arduino Team and contributors.

Provides the Arduino layer, and carries mbedTLS (used by `Verify.h` and for TLS),
LittleFS, Update, and the ESP-IDF components beneath them. The core sources in
`cores/esp32/` state their terms in each file's header rather than in a top-level
license file — the packaged distribution ships none. From `cores/esp32/Arduino.h`:

> This library is free software; you can redistribute it and/or modify it under
> the terms of the GNU Lesser General Public License as published by the Free
> Software Foundation; either version 2.1 of the License, or (at your option) any
> later version.

Canonical text: <https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html>.

### What LGPL asks here, and how this project answers it

The LGPL's central requirement is that whoever receives a compiled work must be
able to **relink it against a modified version of the library**. In embedded
firmware there is no dynamic linking to swap, so the requirement is met the other
way: by making a rebuild possible.

It is, and by construction rather than by effort:

- the complete firmware source is published in this repository under Apache-2.0
- the core version is **pinned and documented** — `docs/ci.md` records 3.3.2 and
  why it must not float
- the build steps are in the README, and the toolchain is publicly available

So a recipient of a `.bin` from this project can install core 3.3.2, modify it
however they wish, and rebuild. Nothing about the build is secret, which is what
makes this straightforward.

**What would change that:** distributing compiled firmware without the
corresponding source, or on hardware a buyer cannot reflash. Neither is the case
today — `Signing.h` gates over-the-air updates, not USB flashing. Locking the
bootloader (ESP32 Secure Boot V2, considered and rejected in
[security.md](Lunette/docs/security.md) for unrelated reasons) is the change that
would make this question sharp rather than settled.

The author of this project is not a lawyer, and this section states the facts and
the reasoning rather than legal advice.

---

## Bundled inside the ESP32 core package

Two components ship inside the core package with their own license files. They
are listed separately from the core because their terms differ from it.

### ESP32 BLE Arduino — Apache-2.0 — *not in the binary*

Copyright © 2017 Neil Kolban.

Ships at `libraries/BLE/` inside the core package, under the Apache License 2.0
— the same license as this project, so its text is the one in [LICENSE](LICENSE).

**This firmware does not use it.** `Bt.h` and `Ams.h` include
`<NimBLEDevice.h>`, and `Bt.h` carries an explicit warning against ever
including the core's `<BLEDevice.h>` alongside it, because NimBLE `#define`s
`BLEDevice`, `BLECharacteristic` and friends as aliases and the two collide. It
is listed here because it is bundled in the toolchain, not because it reaches a
watch.

### libb64 — public domain dedication — *in the binary*

Part of `cores/esp32/`, which the Arduino build compiles with every sketch, so it
travels with the firmware whether or not this project calls base64 directly.

Its license file is a **Copyright-Only Dedication (based on United States law)
or Public Domain Certification**, not one of the common named licenses:

```
The person or persons who have associated work with this document (the
"Dedicator" or "Certifier") hereby either (a) certifies that, to the best of
his knowledge, the work of authorship identified is in the public domain of the
country from which the work is published, or (b) hereby dedicates whatever
copyright the dedicators holds in the work of authorship identified below (the
"Work") to the public domain.

Dedicator makes this dedication for the benefit of the public at large and to
the detriment of the Dedicator's heirs and successors. Dedicator intends this
dedication to be an overt act of relinquishment in perpetuity of all present
and future rights under copyright law, whether vested or contingent, in the
Work.

Dedicator recognizes that, once placed in the public domain, the Work may be
freely reproduced, distributed, transmitted, used, modified, built upon, or
otherwise exploited by anyone for any purpose, commercial or non-commercial,
and in any way, including by methods that have not yet been invented or
conceived.
```

Excerpted; the full text is at `cores/esp32/libb64/LICENSE` in the core package.
It imposes no conditions.

---

Every component above has been read from the copy installed on the build
machine. Nothing in this file is carried over from a summary or from memory of
what a project "usually" uses.
