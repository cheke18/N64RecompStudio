# Compatibilidad en Windows (.exe), bloque A-B

Generado por `scripts/informe_windows.py` el 2026-12-02 07:00 a partir de `scripts/probar_windows.py`.

**Que se comprueba:** cada ROM se recompila a C, se exporta a un proyecto de CMake y se compila con MSVC (Release). El `.exe` se
ejecuta 22 s en un Windows 11 con una RX 6600 (OpenGL 3.3 nucleo y WASAPI): a los 7 s se captura la ventana, se pulsa Start y A
dos veces y se capturan otros dos fotogramas. Despues se borran el proyecto y el `.exe`. No prueba que se pueda jugar.

- ROMs del bloque (inicial A o B): 31. Compilan y arrancan sin cerrarse: 31.
- **Con imagen del juego** (2D / interfaz o 3D): 11 de 31 (35 %); con dibujo parcial: 2. El objetivo de la mitad (16) **no se alcanzo**.

| Veredicto | Juegos |
|---|---|
| 3D | 4 |
| 2D / interfaz | 7 |
| parcial | 2 |
| negra | 9 |
| ruido | 4 |
| atascado en carga | 3 |
| no arranca | 2 |

- **3D / 2D / interfaz**: la captura muestra el juego (geometria, menus, textos).
- **parcial**: dibuja listas graficas pero la imagen es incorrecta o desaparece.
- **negra**: la ventana se queda en negro; el juego arranca hilos pero nunca llega a mostrar nada.
- **ruido**: se ve el framebuffer sin inicializar (memoria basura): el juego aun no ha dibujado.
- **atascado en carga**: se ve la barra de arranque del puerto (el juego no ha enviado ninguna lista grafica).
- **no arranca**: 0 hilos creados.

| Juego | ID | Cobertura | Veredicto | FPS | Audio (muestras/s) | Nota |
|---|---|---|---|---|---|---|
| A Bug_s Life (U) [!].z64 | NBYE | 100.00 % | negra | - | sin audio | imagen de lineas oscuras; un descompresor recorre ~1300 M de direcciones fuera de memoria |
| Aerofighter_s Assault (U) [!].z64 | NERE | 100.00 % | 2D / interfaz | 58 | 22033 | mapa de Tokio con retrato (menu del juego), 59 fps |
| AeroGauge (U) [!].z64 | NAGE | 100.00 % | 2D / interfaz | 30 | 22044 | seleccion de maquina; la linea de audio anota 30 M de muestras descartadas (anillo lleno) |
| Aidyn Chronicles - The First Mage (U) [!].z64 | NAYE | 100.00 % | negra | - | 44088 | tras detectar su osPiStartDma ya no descomprime ceros, abre el audio y lanza una tarea del RSP, pero un hilo salta a una direccion invalida (0x03400008) y no llega a dibujar |
| Armorines - Project S.W.A.R.M. (U) [!].z64 | NARE | 65.50 % | no arranca | - | sin audio | 0 hilos: su bootproc (0x80000488) no llega a crear ninguno |
| Army Men - Air Combat (U) [!].z64 | NACE | 100.00 % | atascado en carga | - | 22043 | barra de arranque; accesos fuera de memoria en bucle como Aidyn |
| Army Men - Sarge_s Heroes (U) [!].z64 | NAME | 100.00 % | negra | - | sin audio | con el arranque corregido crea 10 hilos y ya no se cuelga; espera al SI (mando) sin dibujar |
| Army Men - Sarge_s Heroes 2 (U) [!].z64 | N32E | 100.00 % | 2D / interfaz | 60 | sin audio | menu principal completo a 59 fps; era la ROM que mas ganaba con el arreglo de bootproc |
| Asteroids Hyper 64 (U) [!].z64 | NAHE | 100.00 % | negra | - | sin audio | 7 hilos, 294 DMA; ultimo acceso al AI y al SI |
| Automobili Lamborghini (U) [!].z64 | NLCE | 100.00 % | 2D / interfaz | 4 | 3650 | logotipo y aviso de Controller Pak; ~4 fps |
| Banjo-Kazooie (U) [!].z64 | NBKE | 100.00 % | 3D | 20 | 21993 | logotipo de Nintendo 64 animado y escena de la introduccion; cielo y fondos en negro, audio n_audio estable |
| Banjo-Tooie (U) [!].z64 | NB7E | 100.00 % | 3D | 20 | 22220 | primer plano de la introduccion (rio y pared), no avanza; audio n_audio estable a 20 fps |
| Bassmasters 2000 (U) (!).n64 | NB4E | 100.00 % | ruido | - | sin audio | framebuffer sin inicializar; ultimo acceso al SI |
| Batman Beyond - Return of the Joker (U) [!].z64 | NJQE | 100.00 % | negra | - | sin audio | 10 hilos; espera la tarea del RSP |
| BattleTanx (U) [!].z64 | NBXE | 100.00 % | 2D / interfaz | 30 | 22031 | menu de Controller Pak a 30 fps |
| BattleTanx - Global Assault (U) (!).n64 | NBQE | 100.00 % | 3D | 27 | 22059 | historia con tanques a 27 fps; audio con 20 % de silencio |
| Battlezone - Rise of the Black Dogs (U) (!).n64 | NZOE | 98.28 % | negra | - | sin audio | 11 hilos y 14 llamadas al interprete; ultimo acceso al SI |
| Beetle Adventure Racing! (U) [!].z64 | NNSE | 100.00 % | negra | - | sin audio | 1400 DMA de cartucho y casi nada de E/S; lee la ROM del PIF (0x1FC007FC) |
| Big Mountain 2000 (U) [!].z64 | NMUE | 100.00 % | 2D / interfaz | 30 | 28893 | logotipo y menu a 30 fps, audio estable |
| Bio F.R.E.A.K.S. (U) [!].z64 | NBFE | 100.00 % | parcial | 30 | 44108 | ahora a 30 fps con audio; el texto sale corrupto (verde) y luego negro |
| Blast Corps (U) (V1.1) [!].z64 | NBCE | 100.00 % | 3D | - | 22033 | pantalla de camiones con modelo 3D; 0 fps medidos porque la escena esta casi quieta |
| Blues Brothers 2000 (U) [!].z64 | NBPE | 100.00 % | negra | - | sin audio | 13 hilos; una sola lista grafica; ultimo acceso al SI |
| Body Harvest (U) [!].z64 | NBHE | 100.00 % | atascado en carga | - | sin audio | barra de arranque; ultimo acceso al SI |
| Bomberman 64 (U) [!].z64 | NBME | 100.00 % | atascado en carga | - | sin audio | barra de arranque; 3 hilos, lee la ROM del PIF |
| Bomberman 64 - The Second Attack! (U) [!].z64 | NBVE | 100.00 % | negra | - | sin audio | 8 hilos; ultimo acceso a la interrupcion del MI |
| Bomberman Hero (U) [!].z64 | NBDE | 99.98 % | ruido | - | sin audio | framebuffer sin inicializar; sondea VI_CURRENT |
| Bottom of the 9th (U) (!).n64 | NBOE | 100.00 % | no arranca | - | sin audio | 0 hilos: su arranque (`jr`) no llega a crear ninguno |
| Brunswick Circuit Pro Bowling (U) [!].z64 | NOWE | 100.00 % | ruido | - | sin audio | framebuffer sin inicializar; escribe hasta 0x11FFFFE0 |
| Buck Bumble (U) [!].z64 | NBLE | 100.00 % | 2D / interfaz | 49 | 44139 | menu con ilustracion a 50 fps, audio estable |
| Bust-A-Move 2 - Arcade Edition (U) [!].z64 | NBUE | 100.00 % | parcial | 51 | sin audio | dibuja 1153 listas a 50 fps; la captura final cae en un fundido negro (antes salio una pantalla blanca) |
| Bust-A-Move _99 (U) [!].z64 | NB3E | 99.89 % | ruido | - | sin audio | framebuffer sin inicializar; ~320 M de accesos fuera de memoria |

## Ronda 2 (2-dic-2026)

- **osPiStartDma con marco de pila pequeno** (Aidyn Chronicles y otros): no coincidia con la firma de marco -0x28 y el motor no la enganchaba; la lectura
  del cartucho pasaba por el gestor de PI de la propia libultra y el descompresor arrancaba antes de la DMA. `isCompactPiStartDma` (exportador) la reconoce
  por la forma de su codigo: Aidyn ya no descomprime ceros. A Bug's Life, Army Men: Air Combat y Bust-A-Move 99 **no** eran esta causa: siguen en bucles
  de cientos de millones de accesos (Air Combat limpia un framebuffer cuya direccion sale basura: tabla de punteros 0x800B7934).
- **`G_SETBLENDCOLOR` no es la causa del cielo negro de Banjo-Kazooie**: el juego fija siempre (0,0,0) con alfa 0x80, el umbral del alfa. Se guarda el valor
  (`g_blendColor`) pero no cambia el dibujo. La causa de los fondos sigue sin identificar.
- **Espera del SI**: no se arreglo; Bassmasters no tiene ninguna `osSetEventMesg` reconocible y Army Men 1 registra sus eventos pero el hilo grafico espera una tarea del RSP que nunca llega.
- Nota de captura: durante estas pruebas la **Lupa de Windows** (zoom 200 %) estaba activa en el equipo y ampliaba las capturas; las medidas (fps, audio) no se ven afectadas.

## Causas encontradas en la ronda 1

- **Arranque con memset delante (arreglado)**: Army Men: Sarge's Heroes 2 (y 1) llaman tres veces a una funcion `memset` antes de su
  bootproc; el detector tomaba la primera llamada y ejecutaba el relleno con argumentos a cero, que recorria 4 GiB. Ahora se saltan las
  funciones cortas sin llamadas que acaban en `jr`: Sarge's Heroes 2 pasa a mostrar su menu completo a 59 fps.
- **Descompresores que leen ceros** (Aidyn Chronicles, A Bug's Life, Army Men: Air Combat, Bust-A-Move 99): la funcion de la biblioteca
  del juego que trae los datos del cartucho no los deja en la RDRAM y el descompresor corre sin fin (centenares de millones de accesos
  fuera de memoria). La linea `ACCESO FUERA DE MEMORIA` del registro de Windows da las ultimas funciones recompiladas.
- **Espera del SI** (Army Men 1, Asteroids, Bassmasters, Battlezone, Blues Brothers, Body Harvest): ultimo acceso a los registros del
  mando y nada despues; los hilos esperan colas sin evento registrado (la linea `STATUS2` lo lista).
- **Banjo-Kazooie**: logotipo animado y escena de la introduccion con audio `n_audio` estable, pero cielo y fondos en negro.
  **Banjo-Tooie**: sigue en el primer plano de la introduccion; en Windows se ve igual que en Android (el fallo es del motor, no de la tarjeta).
