# TODO (estado al 2026-12-01)

## Camera tuning (DLL, `src/borderless/dinput8.c`) — HECHO en EM4 Deluxe Steam
- [x] Ratón en el borde: operandos `0x631a4b` (inercia) y `0x631a56` (factor 0.3 de altura).
- [x] Teclado: `call 0x625040` en `0x630c26` (velocidad + inercia propia) y umbral `0x630bdb` → -1
      para que se llame cada frame y pueda frenar suave. Probado por el usuario: "perfe".
- [x] Altura = `cam+0x40 - cam+0x44`, rango aprendido en partida. Defaults 200 ms / 30 % / 150 %.
- [x] Defaults 200 ms / 30 % / 150 % (ajustados por el usuario el 2026-12-01) en GUI, `em4p camtune on` y DLL sin ini; botón «Restore defaults».
- [x] Log de diagnóstico: `debug=1` en em4p.ini escribe em4p_debug.log (quitado del ini del usuario).
- [x] Zoom unlocker sustituido por **angle unlocker** (`em4p angle <min> <max>`): `e4_mincampitch` /
      `e4_maxcampitch` en em4.cfg, grados sobre el horizonte; ambos juegos traen 47 / 74. Zoom de
      ambos juegos devuelto al original (EM4 1400/3500, 911 1400/2850).
- [x] Angle unlocker [experimental]: por debajo de 47° el juego usa el punto del suelo en el centro/esquinas
      de la pantalla (0x558b10), que se va lejísimos. `angle_fix=1` en em4p.ini hace que la DLL lo acerque
      en 4 llamadas: giro (0x6249a2, 0x630dad), esquinas (0x631ec7, se ignoran por debajo de 30°; con mínimo 30 nunca) y minimapa (0x715fc9).
      Sigue inestable: 10° peor, 20° regular. Usuario: dejar en 30° (instalado 30 / 89).
- [ ] Minimapa mueve la cámara sin clic en ángulo bajo (0x7161f2, estado [+0x578]+0xc4 == 3).
- [ ] Quitar `debug=1` del em4p.ini de EM4 y el rastreo con breakpoints de hardware si ya no hace falta.

## Soportar otras versiones (retail 2007 = `em4.st`, 911 = Steam 911 `Em4.exe`)
- [x] Camera tuning busca el código por firmas (`CAM_EDGE_CODE`, `CAM_KB_CODE`) y comprueba las
      constantes 10.0 / 0.3 / 0.01. Probado sin juego (cargando el exe en memoria): bordes en
      0x631a2d / 0x6332ad / 0x63234d y teclado en 0x630bd9 / 0x632459 / 0x6314f9 (Steam / retail / 911);
      puntero al juego 0xa95f18 / 0xa93f18 / 0xa93f18; un exe desconocido no se toca.
- [x] Retail y 911 importan lo mismo (DINPUT8, ClipCursor, ShowWindow, GetForegroundWindow,
      GetAsyncKeyState) y usan la clase BLWNDCLS: borderless y Q/E deberían ir igual.
- [x] Probado por el usuario en 911 (Steam): todo funciona (LAA, borderless, Q/E, WASD, camtune, vídeos).
- [ ] Probar en EM4 retail 2007 (no tenemos instalación).

## Gráficos y cursor (em4.cfg) — 2026-12-01
- [x] Cursor por hardware y gráficos (detail/lighting) DESCARTADOS el 2026-12-01: ratón roto, sin mejora y menos luces. Notas en borderless.c.
- [x] Capturas de Windows: con borderless, la DLL quita DISCL_NOWINKEY/EXCLUSIVE del teclado de DirectInput (tecla Win; el juego pide 0x16 -> 0x6). Probado OK en EM4.
- [ ] Siguiente: consola / modo desarrollador (s_startupconsole, e4_devmode).

## Pendiente general
- [ ] Quitar `em4.st`, `911.st`, `EM4P.exe`, `mempatch.c` del repo (decisión del usuario).
- [ ] README: borderless, resolución, vídeos, WASD, Q/E, camera tuning, ángulo, ImGui, límites de Steam.
- [ ] `guide-english.txt` desactualizada.

## Contexto útil
- El juego del usuario tiene la DLL final con los defaults.
- Desensamblado de referencia: `objdump -d -M intel` sobre el Em4.exe Steam sin DRM del usuario.
- `0xa95f18` → objeto juego; `+0x308e4` → cámara; cámara `+0x40` altura, `+0x4c` min, `+0x50` max.
- `e4_scrollspeed`: objeto `0xa95f40`, valor float en `+0x14` (`0xa95f54`).
