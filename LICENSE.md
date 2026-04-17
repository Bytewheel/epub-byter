# Dual License

This project is available under two licenses depending on build configuration.

## Builds WITHOUT MuPDF — MIT License

When built without MuPDF support (`BYTEWHEEL_HAVE_MUPDF` is not defined), the
following license applies:

---

MIT License

Copyright (c) 2026 ByteWheel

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

---

## Builds WITH MuPDF — GNU Affero General Public License v3.0

When built with MuPDF support (`BYTEWHEEL_HAVE_MUPDF=1`), the resulting binary
is subject to the GNU Affero General Public License v3.0 (AGPL-3.0), as
required by the MuPDF license terms.

The full text of the AGPL-3.0 is available at:
<https://www.gnu.org/licenses/agpl-3.0.html>

Under the AGPL-3.0, you must:

- Distribute the complete corresponding source code with any binary distribution.
- Provide source code access to users who interact with the software over a
  network.
- License any modifications under the same AGPL-3.0 terms.
- Preserve all copyright and license notices.

If you wish to use MuPDF under different terms, commercial licenses are
available from [Artifex Software](https://artifex.com/licensing).
