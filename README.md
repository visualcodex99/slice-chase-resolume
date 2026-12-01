# CODICE Slice Chase (FFGL para Resolume)

Efecto de chase por slices con presets, BPM sync y estela. CODICE VISUAL.

## Compilar (GitHub hace todo)
1. Sube esta carpeta a un repositorio de GitHub (incluida la carpeta `.github`).
2. Pestaña **Actions** → se compila solo en cada subida (o "Run workflow").
3. Cuando salga en verde, abre la ejecución y descarga **CODICE_SliceChase** (zip con la .dll).

## Instalar
Copia `CODICE_SliceChase.dll` en `Documentos\Resolume Arena\Extra Effects` y reinicia Resolume.
Aparece en Effects como **CODICE Slice Chase**.

## Parámetros
| Parámetro | Qué hace |
|---|---|
| Shape | Horizontal, Vertical, Diagonal, Radial, Sweep (radar), Spiral, Center Out H/V, Box, Diamond, Grid, Hex Cells, Hex Rings |
| Order | Forward, Reverse, Ping-Pong, Random (al azar, puede repetir), Shuffle (todas una vez por ciclo, orden nuevo cada ciclo) |
| Motion | Step (salta de slice en slice) / Smooth (barrido continuo; en shapes lineales/radiales y orden Forward/Reverse/Ping-Pong) |
| BPM Sync | Free, 1/16, 1/8, 1/4, 1/2, 1 Bar, 2 Bars, 4 Bars (lo que dura cada paso) |
| Free Speed | Pasos por segundo cuando BPM Sync = Free |
| Slices | Número de divisiones (en Grid/Hex: columnas) |
| Width | Cuántas slices encendidas a la vez |
| Trail | Estela: cuántos pasos tarda en apagarse cada slice (0 = corte seco) |
| Softness | Bordes suaves |
| Gap | Separación negra entre slices |
| Rotation | Gira el patrón (y el inicio del Sweep) |
| Center X / Y | Centro para Radial, Sweep, Spiral, Box, Diamond, Hex Rings |
| Offset | Desfase del ciclo (útil para varias capas con el mismo efecto) |
| Background | Nivel de la imagen en las zonas apagadas (0 = negro) |
| Invert | Recorta la slice activa en vez de mostrarla |
| Restart | Reinicia el chase desde la primera slice |

"Random Slice" = Shape Horizontal o Vertical + Order Random.
