# Third-party notices

Race Rewind is an independent plugin and contains no game files, game code, assets or saves.
It runs on VISE and was developed with reference to these MIT-licensed projects.

## VISE (VI Script Extender)

- Project: <https://github.com/letilav0/VISE>
- Copyright: letilav0 and VISE contributors
- License: MIT
- Use here: plugin runtime, public ABI headers (`vise.h`, `vise.hpp`, `vise_game.hpp`,
  `vise_natives.hpp`), native map and offline SDK host used for testing.
  VISE itself is not included in this package; it must be installed by the user.

## Honest Races

- Project: <https://github.com/utachiwana/gta6-honest-races>
- Copyright (c) 2026 Honest Races contributors
- License: MIT
- Use here: the field values of the 96-byte race rubber-banding parameter block and the
  general VISE native-hook registration pattern (the same approach to identifying race
  opponents). No Honest Races binaries, Lua/ASI files or other code are included.

The MIT license text applicable to both projects:

```text
MIT License

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Grand Theft Auto, GTA, Grand Theft Auto VI and related names are trademarks of their
respective owners. This project is unofficial and is not affiliated with or endorsed by
Rockstar Games or Take-Two Interactive.
