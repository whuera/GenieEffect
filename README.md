# GenieEffect

El efecto "genio" (o "aladino") de macOS para **Windows 11**: al minimizar, la ventana se dobla y cae dentro de su icono en la barra de tareas; al restaurarla, sale de él.

![Cinco momentos de la animación: la ventana se dobla en forma de embudo y cae en su icono](docs/embudo.svg)

También puede poner **botones redondos** de cerrar, minimizar y maximizar, con acabado de cristal, sobre los de Windows.

- **Ventana viva:** no es una captura. Un vídeo sigue moviéndose mientras la ventana se deforma.
- **Sin flash:** la app espera a que la animación esté en pantalla antes de cambiar de estado.
- **Reversible:** si restauras a mitad de camino, la animación da la vuelta desde donde está.
- **Ligero:** un ejecutable y una DLL en C++, sin dependencias. En reposo no usa apenas CPU.

> [!WARNING]
> Usa funciones **no documentadas** de Windows y carga una DLL en otras aplicaciones. Una actualización de Windows puede romperlo, y un antivirus o un anti-cheat podría quejarse. Lee [La DLL y los juegos](#la-dll-y-los-juegos) antes de usarlo.

## Contenido

- [Instalar y usar](#instalar-y-usar)
- [Opciones](#opciones)
- [La DLL y los juegos](#la-dll-y-los-juegos)
- [Cómo funciona](#cómo-funciona)
- [Mapa del código](#mapa-del-código)
- [Medir el flash](#medir-el-flash)
- [Mejorarlo o hacer un fork](#mejorarlo-o-hacer-un-fork)
- [Límites conocidos](#límites-conocidos)

## Instalar y usar

Necesitas Windows 11 de 64 bits, **Visual C++** (sirven las Build Tools de Visual Studio 2022) y el **SDK de Windows**. No hay binarios publicados: se compila en unos segundos.

```bat
git clone https://github.com/whuera/GenieEffect.git
cd GenieEffect
build.cmd
build\GenieEffect.exe
```

`GenieEffect.exe` y `GenieHook.dll` deben estar en la misma carpeta.

El programa vive en un icono junto al reloj (quizá dentro de la flecha `^`). Haz clic en él, o abre otra vez el ejecutable, para ver el **panel de ajustes**: efecto genio, velocidad, botones redondos y su orden, e inicio con Windows. Los cambios se aplican al momento. Mantén **Mayús** al minimizar o restaurar para verlo a cámara lenta.

**Para desinstalarlo:** desmarca *Iniciar con Windows*, elige *Salir* y borra la carpeta. También puedes eliminar la clave `HKCU\Software\GenieEffect` del registro.

## Opciones

Las habituales están en el panel. Todas se guardan en `GenieEffect.ini`, junto al ejecutable. Si editas el archivo a mano, reinicia el programa.

```ini
[genie]
duration_ms=420
exclude=juego.exe,otra.exe
```

| Opción | Por defecto | Qué hace |
|---|---|---|
| `duration_ms` | `420` | Duración de la animación, de 120 a 10000 ms |
| `effect` | `1` | Efecto genio |
| `round_buttons` | `0` | Botones redondos |
| `windows_order` | `0` | Orden de los botones: `0` = cerrar, minimizar, maximizar; `1` = el de Windows |
| `strips` | `28` | Franjas en que se corta la ventana, de 16 a 160. Más franjas dan una curva más fina, pero la animación tarda más en arrancar |
| `exclude` | vacío | Programas sin efecto y sin DLL, separados por comas |
| `hook` | `1` | `0` = no carga la DLL en ninguna app. Puede verse un fotograma suelto |
| `native_off` | `1` | Solo para apps sin la DLL: apaga sus transiciones nativas, también las de maximizar y cerrar. Con `0` se verían dos animaciones a la vez |
| `keep_ready` | `0` | `1` = deja la capa de dibujo siempre lista. Experimental: apenas ahorra tiempo |
| `log` | `0` | `1` = guarda tiempos en `GenieEffect.log` y la lista de apps en `GenieEffect.apps.log` |

## La DLL y los juegos

Para evitar el flash hay que enterarse de que una ventana se va a minimizar **antes** de que ocurra, y eso solo se puede hacer desde dentro de la app. Por eso `GenieHook.dll` se carga en las aplicaciones con `SetWindowsHookEx`, la API estándar de Windows.

- **Qué hace:** detecta minimizar y restaurar, y atiende tres órdenes de GenieEffect. También avisa cuando se mueve una ventana con botones redondos. Uno de sus ganchos ve pasar los mensajes de ventana de la app, pero ignora todos los que no son suyos. No guarda ni envía nada, y no usa la red. Son unas 150 líneas, comentarios incluidos: [`src/hook.cpp`](src/hook.cpp).
- **Dónde no entra:** carpetas de Steam, Epic, Riot, Xbox, Battle.net, EA, Ubisoft, GOG, Rockstar y Roblox, los juegos que registra la Game Bar y las ventanas a pantalla completa.
- **Qué puede escaparse:** un juego en otra carpeta, abierto en ventana. Añádelo a `exclude` **antes de abrirlo**.
- **Si GenieEffect falla:** Windows descarga la DLL y esta vuelve a mostrar cualquier ventana que estuviera oculta.

## Cómo funciona

Windows no permite cambiar su animación de minimizar. GenieEffect dibuja la suya encima y esconde el cambio real debajo.

### Las piezas

```mermaid
flowchart TB
    subgraph app["Cada aplicación"]
        win["Ventana real"] -- "voy a cambiar" --> dll["GenieHook.dll"]
    end

    subgraph exe["GenieEffect.exe"]
        hooks["HookManager<br/>decide dónde entra la DLL"]
        engine["Engine<br/>crea y anima la copia"]
        bar["TaskbarLocator<br/>busca el botón de la app"]
        cloak["Cloaker<br/>oculta desde fuera"]
        hooks ~~~ engine
        bar --> engine
        engine -. "respaldo" .-> cloak
    end

    subgraph windows["Windows"]
        dwm["DWM<br/>ventana viva en la GPU"]
        shell["Explorer<br/>barra de tareas"]
    end

    hooks -- "instala" --> dll
    dll <-- "Pre / Cmd" --> engine
    engine -- "miniaturas" --> dwm
    bar -- "UI Automation" --> shell
    cloak -.-> shell
```

Hay dos caminos. El **principal** usa la DLL y no tiene flash. El de **respaldo** (líneas discontinuas) reacciona a los avisos `WinEvent`, cuando el cambio ya empezó; lo usan los juegos y las apps de 32 bits, abiertas como administrador o que bloquean ganchos.

### Minimizar

```mermaid
sequenceDiagram
    participant A as App
    participant D as GenieHook.dll
    participant G as GenieEffect
    participant W as DWM

    A->>D: HCBT_MINMAX (voy a minimizar)
    D->>G: Pre 1
    Note over A,D: la app queda en pausa
    G->>W: copia viva de la ventana, en franjas
    G->>W: mostrarla justo encima de la real
    G->>W: esperar dos fotogramas (DwmFlush x2)
    G-->>D: 1 (yo me encargo)
    D->>W: apagar la transición nativa
    D-->>A: adelante
    A->>W: la ventana real desaparece bajo la copia
    loop cada fotograma
        G->>W: deformar las franjas
    end
    G->>D: Cmd 2 (devolver la transición nativa)
```

### Restaurar

```mermaid
sequenceDiagram
    participant A as App
    participant D as GenieHook.dll
    participant G as GenieEffect
    participant W as DWM

    A->>D: HCBT_MINMAX (voy a restaurar)
    D->>G: Pre 2
    G->>W: preparar la copia dentro del icono
    G-->>D: 1 (yo me encargo)
    D->>W: ocultar la ventana y apagar su transición
    D-->>A: adelante
    A->>W: la ventana vuelve a su sitio, pero oculta
    loop cada fotograma
        G->>W: deformar las franjas en sentido inverso
    end
    G->>D: Cmd 1 (muéstrate)
    D->>W: la real aparece debajo de la copia, idéntica
    Note over G,W: se confirma que ya se ve
    G->>W: retirar la copia
    G->>D: Cmd 2 (devolver la transición nativa)
```

### Una franja por dentro

`DwmpCreateSharedThumbnailVisual` devuelve la ventana como un visual de DirectComposition. Hay una por franja, y cada franja son tres visuales anidados:

```mermaid
flowchart TD
    overlay["Capa transparente<br/>detrás de la barra de tareas"] --> root["Raíz de la animación"]
    root --> h1["holder<br/>deformación 3D"]
    root --> h2["holder"]
    root --> hn["... 28 franjas"]
    h1 --> c1["clip<br/>recorta su franja"]
    c1 --> t1["thumb<br/>ventana entera, viva"]
```

**El orden importa.** El recorte tiene que estar *dentro* de la deformación. Si ambos van en el mismo visual, DirectComposition recorta después de deformar y el embudo sale cortado.

### La forma del embudo

El avance `p` va de 0 (ventana completa) a 1 (dentro del icono). Hay dos movimientos solapados:

| Movimiento | Cuándo | Qué hace |
|---|---|---|
| `bend` | del 0 al 42 % | La base se estira hacia el icono y los lados se curvan |
| `slide` | del 16 al 100 % | El borde superior baja, acelerando |

Cada franja es un rectángulo que debe acabar convertido en trapecio. Con escalar e inclinar no basta, porque los bordes quedarían escalonados: hace falta una **homografía**, una transformación con perspectiva.

Para una franja de ancho $w$ y alto $h$, cuyo borde superior va de $l_0$ a $r_0$ a la altura $y_0$ y el inferior de $l_1$ a $r_1$ a la altura $y_1$:

$$X = \frac{A x + B y + l_0}{G y + 1} \qquad Y = \frac{E y + y_0}{G y + 1}$$

Al exigir que las cuatro esquinas coincidan sale:

$$D = \frac{r_0 - l_0}{r_1 - l_1} \quad A = \frac{r_0 - l_0}{w} \quad G = \frac{D - 1}{h} \quad B = \frac{l_1 D - l_0}{h} \quad E = \frac{y_1 D - y_0}{h}$$

El borde inferior de una franja usa los mismos números que el superior de la siguiente, así que encajan sin huecos. Todo está en `Engine::Layout`.

### Los botones redondos

Cada ventana recibe una pequeña ventana nuestra, la *barrita*, colocada justo encima de sus botones. La app no se modifica: si GenieEffect se cierra, reaparecen los de Windows.

- **Dónde van:** se pregunta a la app qué hay en cada punto de su barra de título (`WM_NCHITTEST`) y se contrasta con la medida de DWM.
- **Cómo tapan los nativos:** se estira una columna de dos píxeles de la propia barra de título, en vivo. El color cambia solo con el tema y el foco.
- **Cómo siguen a la ventana:** la DLL avisa en cuanto se mueve. Sin DLL se usa un `WinEvent` por hilo.
- **Durante el genio:** la copia animada lleva los mismos botones, y la barrita se esconde hasta que termina.

Van a la derecha porque a la izquierda, como en macOS, taparían pestañas y menús. Con ellos no aparece el menú de diseños al pasar por maximizar; `Win + Z` lo sigue abriendo.

## Mapa del código

| Archivo | Contenido |
|---|---|
| [`src/hook.cpp`](src/hook.cpp) | La DLL: avisa antes del cambio y oculta o muestra la ventana desde dentro |
| [`src/main.cpp`](src/main.cpp) | El programa. Está dividido en secciones, en el orden de la tabla siguiente |
| [`src/buttons.h`](src/buttons.h) | Los botones redondos: localizar, dibujar, colocar y pulsar |
| [`src/panel.h`](src/panel.h) | El panel de ajustes |
| [`tools/test.cpp`](tools/test.cpp) | Medidor de flash: graba y analiza cada fotograma |
| [`tools/runtest.ps1`](tools/runtest.ps1) | Compila, abre GenieEffect y lanza el medidor |
| [`tools/runbuttons.ps1`](tools/runbuttons.ps1) | Prueba el aspecto, los clics y el arrastre de los botones redondos |
| [`tools/testchrome.ps1`](tools/testchrome.ps1) | La misma prueba con Chrome o Edge y un perfil temporal |

| En `main.cpp` | Responsabilidad |
|---|---|
| `Config` | Leer `GenieEffect.ini` |
| `Cloaker` | Ocultar ventanas a través del shell (respaldo) y recuperarlas tras un fallo |
| `HookManager` | Decidir en qué apps entra la DLL, instalarla y retirarla |
| `TaskbarLocator` | Encontrar el botón de cada app, en un hilo aparte |
| `Engine` | Crear la copia (`Build`), darle forma (`Layout`), avanzar (`Tick`) y arrancar: `Pre` con DLL, `Start` sin ella |
| `MainProc`, `wWinMain` | Bandeja del sistema, eventos y bucle principal |

## Medir el flash

Un fallo de un solo fotograma dura 8 ms: se nota, pero es difícil señalarlo. El medidor graba **cada fotograma** que llega a la pantalla y calcula qué parte de la ventana se ve en cada uno.

```powershell
tools\runtest.ps1              # camino principal
tools\runtest.ps1 -hook 0      # respaldo, para comparar
tools\runtest.ps1 -ms 4000     # a cámara lenta
tools\testchrome.ps1           # con Chrome; ejecuta antes runtest.ps1
```

Esto es lo que se ve al restaurar, en `milisegundo:superficie visible (%)`. Los saltos se marcan con `<<`:

```text
respaldo    10:95  21:0<<  27:0  43:0  300:0  320:1  328:2 ...   <- la ventana asoma un fotograma
principal   19:0   24:0    51:0  71:0  81:0   89:0   97:1  ...   <- limpio
```

En la prueba `max` es normal que aparezca un salto: es la animación nativa de maximizar.

- **Se ve en tu pantalla:** abre un fondo gris y una ventana de colores durante unos segundos. No toques nada mientras tanto.
- **Privacidad:** si otra ventana se pone delante, la toma se descarta.
- **Ojo:** `runtest.ps1` sobrescribe `build\GenieEffect.ini`.

## Mejorarlo o hacer un fork

1. Haz un fork, clónalo y crea una rama.
2. Ejecuta `tools\runtest.ps1` **antes** de tocar nada, para tener una referencia de tu equipo.
3. Haz el cambio y repite la prueba. Minimizar y restaurar deben seguir en `SALTOS=0`.
4. Si cambias la DLL, comprueba también que nada quede oculto si el programa muere. Con GenieEffect abierto y `duration_ms=3000`, ejecuta `build\test.exe 3000 kill`: debe terminar en `despues=0`.
5. Abre el pull request e indica tu versión de Windows, la GPU y los hercios de tu pantalla.

El estilo está en `.clang-format`.

**Por dónde empezar**

| Quiero... | Mira... |
|---|---|
| Cambiar la forma o el ritmo | `Engine::Layout` |
| Excluir otra tienda de juegos | `HookManager::IsGame` |
| Mejorar a qué icono cae | `TaskbarLocator::Target` |
| Cambiar el dibujo de los botones | `CaptionButtons::Shade` y `Glyph` |
| Añadir ajustes al panel | `kControls` y `Panel::Command` |

**Ideas pendientes**

- [ ] Sombra durante la animación: ahora desaparece al empezar y vuelve al final.
- [ ] Efecto al abrir y cerrar aplicaciones.
- [ ] DLL de 32 bits, para que esas apps usen el camino principal.
- [ ] Probar y ajustar con varios monitores y con la barra oculta automáticamente.
- [ ] Binarios firmados y un instalador.

**Lecciones que ahorran tiempo**

- **Los avisos `WinEvent` llegan tarde.** `EVENT_SYSTEM_MINIMIZESTART` tardó unos 4 ms, y para entonces la ventana ya estaba minimizada.
- **`GetMessage` puede dormirse con trabajo pendiente.** Atiende por dentro los mensajes enviados con `SendMessage` y sigue esperando. Hay que publicar un `WM_NULL` para despertar el bucle.
- **Que `SetWindowsHookEx` no falle no significa que la DLL haya entrado.** Por eso existe el saludo `Hello`.
- **La DLL queda bloqueada mientras alguna app la use.** `build.cmd` la renombra antes de compilar.

**Si una actualización de Windows lo rompe**, revisa por este orden: el ordinal 147 de `dwmapi.dll`, las interfaces del principio de `main.cpp` y la clase `Taskbar.TaskListButtonAutomationPeer` de los botones de la barra.

## Límites conocidos

- Solo se ha probado en un equipo: Windows 11 Pro (compilación 26300), RTX 4060 Laptop, 2880×1800 a 120 Hz y un monitor. Se probó con ventanas propias y con Chrome.
- Anima 6 ventanas a la vez como máximo; el resto cambia sin efecto.
- No anima al abrir ni cerrar aplicaciones.
- Los botones redondos no salen en apps abiertas como administrador ni en las que no declaran dónde están los suyos.
- En las apps que usan el camino de respaldo puede verse un fotograma suelto.

## Licencia

[MIT](LICENSE). Puedes usarlo, modificarlo y distribuirlo, también con fines comerciales, si conservas el aviso de copyright.

GenieEffect es un proyecto independiente, sin relación con Apple ni Microsoft.
