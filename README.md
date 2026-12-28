# GenieEffect

Efecto "genio" de macOS al minimizar y restaurar ventanas en Windows 11 (x64).

## Compilar y ejecutar
Requiere Visual C++ (Build Tools 2022) y el SDK de Windows.

    build.cmd
    build\GenieEffect.exe

Icono en la bandeja: activar o pausar, velocidad, iniciar con Windows y salir.
Mantén Mayús al minimizar o restaurar para verlo en cámara lenta.

## Opciones: GenieEffect.ini (junto al .exe)

    [genie]
    duration_ms=420
    strips=28
    exclude=juego.exe,otra.exe
    hook=1
    log=0

- `exclude`: apps en las que no quieres el efecto ni la DLL.
- `hook=0`: no carga la DLL en ninguna app. Puede volver a verse un fotograma suelto al minimizar o restaurar.
- `log=1`: guarda tiempos en `GenieEffect.log` y, en `GenieEffect.apps.log`, en qué apps entró la DLL.

## Cómo funciona
1. `GenieHook.dll` se carga por hilo con `SetWindowsHookEx`. `HCBT_MINMAX` avisa **antes** de minimizar o restaurar y la app espera.
2. `DwmpCreateSharedThumbnailVisual` (dwmapi, ordinal 147) da la superficie viva de la ventana en GPU.
3. DirectComposition la divide en franjas, cada una con una homografía rectángulo -> trapecio.
4. Con la copia ya en pantalla se suelta la app. Al restaurar, la ventana nace oculta (`DWMWA_CLOAK`) y aparece debajo de la copia al final.
5. UI Automation localiza el botón de la app en la barra de tareas.

## La DLL
- Solo mira minimizar/restaurar y un mensaje propio. No lee teclado, texto ni contenido, y no usa la red.
- No entra en juegos: carpetas de Steam, Epic, Riot, Xbox, Battle.net, EA, Ubisoft, GOG, Rockstar y Roblox, la lista de juegos de la Game Bar y ventanas a pantalla completa. Un juego en otra carpeta y en ventana puede no detectarse: añádelo a `exclude`.
- Si GenieEffect se cierra o falla, la DLL se descarga y muestra cualquier ventana oculta.
- Las apps de 32 bits, las abiertas como administrador y las que bloquean ganchos usan la vía de respaldo.

## Medir el flash
`tools\runtest.ps1` graba cada fotograma de una ventana propia y marca los saltos con `<<`. `tools\testchrome.ps1` hace lo mismo con Chrome y un perfil temporal.

## Límites
- 2 es una API no documentada: una actualización de Windows puede romperla.
- No anima al abrir ni cerrar apps, y solo 6 ventanas a la vez.

## Licencia
MIT. Ver [LICENSE](LICENSE).
