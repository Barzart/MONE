# MONE Letra

La letra del sistema MONE: una mezcla de Liberation Sans (parecida a Arial)
y Liberation Serif (parecida a Times New Roman), en regular y negrita.

- `MONELetra-Regular.ttf` y `MONELetra-Bold.ttf`: la letra.
- `OFL.txt`: su licencia, la SIL Open Font License 1.1 (igual que Liberation).
  No usa los nombres reservados de Liberation.

Al compilar, `scripts/hacer-letra.py` la convierte en letras ya dibujadas
(con bordes suaves) de varios tamaños para el kernel y para `gdi32.dll`.

---

MONE's system font: a blend of Liberation Sans (Arial-like) and Liberation
Serif (Times New Roman-like), regular and bold, under the SIL Open Font
License 1.1 (`OFL.txt`). At build time `scripts/hacer-letra.py` turns it into
pre-rendered, anti-aliased glyphs in several sizes for the kernel and
`gdi32.dll`.
