# Compatibilidad en Windows (.exe), bloque A-B

Generado por `scripts/informe_windows.py` el 2026-12-04 16:12 a partir de `scripts/probar_windows.py`.

**Que se comprueba:** cada ROM se recompila a C, se exporta a un proyecto de CMake y se compila con MSVC (Release). El `.exe` se
ejecuta 22 s en un Windows 11 con una RX 6600 (OpenGL 3.3 nucleo y WASAPI): a los 7 s se captura la ventana, se pulsa Start y A
dos veces y se capturan otros dos fotogramas. Despues se borran el proyecto y el `.exe`. No prueba que se pueda jugar.

- ROMs del bloque (inicial A o B): 291. Compilan y arrancan sin cerrarse: 281.
- **Con imagen del juego** (2D / interfaz o 3D): 11 de 291 (4 %); con dibujo parcial: 2. El objetivo de la mitad (16) **no se alcanzo**.

| Veredicto | Juegos |
|---|---|
| 3D | 4 |
| 2D / interfaz | 7 |
| parcial | 2 |
| negra | 9 |
| ruido | 4 |
| atascado en carga | 3 |
| no arranca | 2 |
| sin revisar | 260 |

- **3D / 2D / interfaz**: la captura muestra el juego (geometria, menus, textos).
- **parcial**: dibuja listas graficas pero la imagen es incorrecta o desaparece.
- **negra**: la ventana se queda en negro; el juego arranca hilos pero nunca llega a mostrar nada.
- **ruido**: se ve el framebuffer sin inicializar (memoria basura): el juego aun no ha dibujado.
- **atascado en carga**: se ve la barra de arranque del puerto (el juego no ha enviado ninguna lista grafica).
- **no arranca**: 0 hilos creados.

| Juego | ID | Cobertura | Veredicto | FPS | Audio (muestras/s) | Nota |
|---|---|---|---|---|---|---|
| A Bug_s Life (U) [!].z64 | NBYE | 100.00 % | negra | - | sin audio | imagen de lineas oscuras; un descompresor recorre ~1300 M de direcciones fuera de memoria |
| Aerofighter_s Assault (U) [!].z64 | NERE | 100.00 % | 2D / interfaz | 59 | 22082 | mapa de Tokio con retrato (menu del juego), 59 fps |
| AeroGauge (U) [!].z64 | NAGE | 100.00 % | 2D / interfaz | 30 | 22040 | seleccion de maquina; la linea de audio anota 30 M de muestras descartadas (anillo lleno) |
| Aidyn Chronicles - The First Mage (U) [!].z64 | NAYE | 100.00 % | negra | - | 44238 | tras detectar su osPiStartDma ya no descomprime ceros, abre el audio y lanza una tarea del RSP, pero un hilo salta a una direccion invalida (0x03400008) y no llega a dibujar |
| Armorines - Project S.W.A.R.M. (U) [!].z64 | NARE | 65.50 % | no arranca | - | sin audio | 0 hilos: su bootproc (0x80000488) no llega a crear ninguno |
| Army Men - Air Combat (U) [!].z64 | NACE | 100.00 % | atascado en carga | 60 | 22046 | barra de arranque; accesos fuera de memoria en bucle como Aidyn |
| Army Men - Sarge_s Heroes (U) [!].z64 | NAME | 100.00 % | negra | - | sin audio | con el arranque corregido crea 10 hilos y ya no se cuelga; espera al SI (mando) sin dibujar |
| Army Men - Sarge_s Heroes 2 (U) [!].z64 | N32E | 100.00 % | 2D / interfaz | 60 | sin audio | menu principal completo a 59 fps; era la ROM que mas ganaba con el arreglo de bootproc |
| Asteroids Hyper 64 (U) [!].z64 | NAHE | 100.00 % | negra | - | sin audio | 7 hilos, 294 DMA; ultimo acceso al AI y al SI |
| Automobili Lamborghini (U) [!].z64 | NLCE | 100.00 % | 2D / interfaz | 4 | 3651 | logotipo y aviso de Controller Pak; ~4 fps |
| Banjo-Kazooie (U) [!].z64 | NBKE | 100.00 % | 3D | 20 | 21999 | logotipo de Nintendo 64 animado y escena de la introduccion; cielo y fondos en negro, audio n_audio estable |
| Banjo-Tooie (U) [!].z64 | NB7E | 100.00 % | 3D | 20 | 22024 | primer plano de la introduccion (rio y pared), no avanza; audio n_audio estable a 20 fps |
| Bassmasters 2000 (U) (!).n64 | NB4E | 100.00 % | ruido | - | sin audio | framebuffer sin inicializar; ultimo acceso al SI |
| Batman Beyond - Return of the Joker (U) [!].z64 | NJQE | 100.00 % | negra | - | sin audio | 10 hilos; espera la tarea del RSP |
| BattleTanx (U) [!].z64 | NBXE | 100.00 % | 2D / interfaz | 30 | 22042 | menu de Controller Pak a 30 fps |
| BattleTanx - Global Assault (U) (!).n64 | NBQE | 100.00 % | 3D | 27 | 22043 | historia con tanques a 27 fps; audio con 20 % de silencio |
| Battlezone - Rise of the Black Dogs (U) (!).n64 | NZOE | 98.28 % | negra | - | sin audio | 11 hilos y 14 llamadas al interprete; ultimo acceso al SI |
| Beetle Adventure Racing! (U) [!].z64 | NNSE | 100.00 % | negra | - | sin audio | 1400 DMA de cartucho y casi nada de E/S; lee la ROM del PIF (0x1FC007FC) |
| Big Mountain 2000 (U) [!].z64 | NMUE | 100.00 % | 2D / interfaz | 30 | 28920 | logotipo y menu a 30 fps, audio estable |
| Bio F.R.E.A.K.S. (U) [!].z64 | NBFE | 100.00 % | parcial | 30 | 44088 | ahora a 30 fps con audio; el texto sale corrupto (verde) y luego negro |
| Blast Corps (U) (V1.1) [!].z64 | NBCE | 100.00 % | 3D | - | 22044 | pantalla de camiones con modelo 3D; 0 fps medidos porque la escena esta casi quieta |
| Blues Brothers 2000 (U) [!].z64 | NBPE | 100.00 % | negra | - | sin audio | 13 hilos; una sola lista grafica; ultimo acceso al SI |
| Body Harvest (U) [!].z64 | NBHE | 100.00 % | atascado en carga | - | sin audio | barra de arranque; ultimo acceso al SI |
| Bomberman 64 (U) [!].z64 | NBME | 100.00 % | atascado en carga | - | sin audio | barra de arranque; 3 hilos, lee la ROM del PIF |
| Bomberman 64 - The Second Attack! (U) [!].z64 | NBVE | 100.00 % | negra | - | sin audio | 8 hilos; ultimo acceso a la interrupcion del MI |
| Bomberman Hero (U) [!].z64 | NBDE | 99.98 % | ruido | - | sin audio | framebuffer sin inicializar; sondea VI_CURRENT |
| Bottom of the 9th (U) (!).n64 | NBOE | 100.00 % | no arranca | - | sin audio | 0 hilos: su arranque (`jr`) no llega a crear ninguno |
| Brunswick Circuit Pro Bowling (U) [!].z64 | NOWE | 100.00 % | ruido | - | sin audio | framebuffer sin inicializar; escribe hasta 0x11FFFFE0 |
| Buck Bumble (U) [!].z64 | NBLE | 100.00 % | 2D / interfaz | 47 | 44101 | menu con ilustracion a 50 fps, audio estable |
| Bust-A-Move 2 - Arcade Edition (U) [!].z64 | NBUE | 100.00 % | parcial | 51 | sin audio | dibuja 1153 listas a 50 fps; la captura final cae en un fundido negro (antes salio una pantalla blanca) |
| Bust-A-Move _99 (U) [!].z64 | NB3E | 99.89 % | ruido | - | sin audio | framebuffer sin inicializar; ~320 M de accesos fuera de memoria |
| California Speed (U) [!].z64 | NCLE | 95.68 % | sin revisar | - | sin audio |  |
| Carmageddon 64 (U) [!].z64 | NCDE | 100.00 % | sin revisar | 60 | sin audio |  |
| Castlevania - Legacy of Darkness (U) [!].z64 | ND4E | 100.00 % | sin revisar | 30 | 44206 |  |
| Chameleon Twist (U) (!).n64 | NCTE | 99.95 % | sin revisar | - | sin audio |  |
| Chameleon Twist 2 (U) (!).n64 | N2VE | 100.00 % | sin revisar | - | sin audio |  |
| Charlie Blast_s Territory (U) [!].z64 | NCBE | 99.89 % | sin revisar | 20 | sin audio |  |
| Chopper Attack (U) [!].z64 | NCHE | 100.00 % | sin revisar | - | 44197 |  |
| Clay Fighter - Sculptor_s Cut (U) [!].z64 | NC2E | 100.00 % | sin revisar | - | sin audio |  |
| Clay Fighter 63 1-3 (U) [!].z64 | NCFE | 100.00 % | sin revisar | 60 | sin audio |  |
| Command & Conquer (U) [!].z64 | NCCE | 94.58 % | sin revisar | - | 22045 |  |
| Command and Conquer 3D (U) (!).n64 | NCCE | 94.58 % | sin revisar | - | 22042 |  |
| Conker_s Bad Fur Day (U) [!].z64 | NFUE | 100.00 % | sin revisar | - | sin audio |  |
| Cruis_n Exotica (U) [!].z64 | NXOE | 100.00 % | sin revisar | - | 22046 |  |
| Cruis_n USA (U) (V1.2) [!].z64 | NCUE | 100.00 % | sin revisar | - | sin audio |  |
| Cruis_n World (U) [!].z64 | NCWE | 100.00 % | sin revisar | - | sin audio |  |
| CyberTiger (U) [!].z64 | NT4E | 100.00 % | sin revisar | - | sin audio |  |
| Dark Rift (U) [!].z64 | NDKE | 100.00 % | sin revisar | 60 | 7844 |  |
| Deadly Arts (U) [!].z64 | NGAE | 99.96 % | sin revisar | - | 44088 |  |
| Destruction Derby 64 (U) (!).n64 | NDEE | 100.00 % | sin revisar | 52 | sin audio |  |
| Diddy Kong Racing (U) (M2) (V1.1) [!].z64 | NDYE | 100.00 % | sin revisar | 30 | 22039 |  |
| Disney_s Donald Duck - Goin_ Quackers (U) [!].z64 | NDQE | 100.00 % | sin revisar | - | sin audio |  |
| Disney_s Tarzan (U) [!].z64 | NTAE | 100.00 % | sin revisar | - | sin audio |  |
| Donkey Kong 64 (U) [!].z64 | NDOE | 100.00 % | sin revisar | 8 | 19678 |  |
| Doom 64 (U) [!].z64 | NDME | 100.00 % | sin revisar | 30 | 22060 |  |
| DOOM64.V64 | NDME | 100.00 % | sin revisar | 30 | 22041 |  |
| Dr. Mario 64 (U) [!].z64 | NN6E | 100.00 % | sin revisar | - | 31995 |  |
| Dual Heroes (U) [!].z64 | NDHE | 100.00 % | sin revisar | - | 31997 |  |
| Duck Dodgers Starring Daffy Duck (U) [!].z64 | NDUE | 100.00 % | sin revisar | 60 | 24023 |  |
| Duke Nukem 64 (U) [!].z64 | NDNE | 100.00 % | sin revisar | 30 | sin audio |  |
| Earthworm Jim 3D (U) [!].z64 | NJME | 100.00 % | sin revisar | - | sin audio |  |
| ECW Hardcore Revolution (U) [!].z64 | NWIE | 99.97 % | sin revisar | - | sin audio |  |
| Elmo_s Letter Adventure (U) [!].z64 | NELE | 99.80 % | sin revisar | 60 | sin audio |  |
| Elmo_s Number Journey (U) [!].z64 | NENE | 99.81 % | sin revisar | 60 | sin audio |  |
| Excitebike 64 (U) (!).n64 | NMXE | 99.94 % | sin revisar | - | sin audio |  |
| Extreme-G (U) [!].z64 | NEGE | 99.64 % | sin revisar | - | sin audio |  |
| Extreme-G XG2 (U) [!].z64 | NG2E | 98.80 % | sin revisar | 22 | 22091 |  |
| F-1 Pole Position 64 (U) [!].z64 | NHGE | 100.00 % | sin revisar | - | sin audio |  |
| F-1 World Grand Prix (U) [!].z64 | NFWE | 100.00 % | sin revisar | - | sin audio |  |
| F-Zero X (U) [!].z64 | CFZE | 100.00 % | sin revisar | - | sin audio |  |
| F1_World_Grand_Prix2(E).v64 | NF2P | 100.00 % | sin revisar | - | sin audio |  |
| FIFA - Road to World Cup 98 (U) [!].z64 | N8IE | 100.00 % | sin revisar | - | sin audio |  |
| FIFA 99 (U) [!].z64 | N9FE | 100.00 % | sin revisar | - | sin audio |  |
| FIFA Soccer 64 (U) (M3) [!].z64 | N7IE | 99.97 % | sin revisar | - | sin audio |  |
| Fighter_s Destiny (U) [!].z64 | NKAE | 100.00 % | sin revisar | - | sin audio |  |
| Fighter_s Destiny 2 (U) [!].z64 | NFGE | 100.00 % | sin revisar | - | sin audio |  |
| Fighting Force 64 (U) [!].z64 | NFFE | 100.00 % | sin revisar | - | sin audio |  |
| Flying Dragon (U) [!].z64 | NFDE | 99.92 % | sin revisar | 96 | 22079 |  |
| Forsaken 64 (U) [!].z64 | NFOE | 100.00 % | sin revisar | 16 | sin audio |  |
| Fox Sports College Hoops _99 (U) [!].z64 | NF9E | 100.00 % | sin revisar | 60 | 22097 |  |
| Gauntlet Legends (U) (!).n64 | NGXE | 99.85 % | sin revisar | - | sin audio |  |
| Gex 3 - Deep Cover Gecko (U) [!].z64 | NX3E | 100.00 % | sin revisar | - | sin audio |  |
| Gex 64 - Enter the Gecko (U) (!).n64 | NX2E | 100.00 % | sin revisar | - | sin audio |  |
| Glover (U) [!].z64 | NGVE | 100.00 % | sin revisar | - | sin audio |  |
| Goemon_s Great Adventure (U) [!].z64 | NGME | 99.44 % | sin revisar | - | sin audio |  |
| Golden Nugget 64 (U) [!].z64 | NGNE | 100.00 % | sin revisar | - | 6241 |  |
| GoldenEye 007 (U) [!].z64 | NGEE | 99.95 % | sin revisar | 12 | 19969 |  |
| GT 64 Championship Edition (U) [!].z64 | NGCE | 100.00 % | sin revisar | - | 47055 |  |
| Harvest Moon 64 (U) [!].z64 | NYWE | 100.00 % | sin revisar | - | sin audio |  |
| Hercules - The Legendary Journeys (U) [!].z64 | NHCE | 100.00 % | sin revisar | 60 | sin audio |  |
| Hexen (U) [!].z64 | NHXE | 97.80 % | sin revisar | - | 22092 |  |
| Hey You, Pikachu! (U) [!].z64 | NPGE | 100.00 % | sin revisar | 46 | 30437 |  |
| Hot Wheels Turbo Racing (U) [!].z64 | NHWE | 100.00 % | sin revisar | - | 16016 |  |
| Hybrid Heaven (U) [!].z64 | NHVE | 98.04 % | sin revisar | 47 | 44215 |  |
| Hydro Thunder (U) [!].z64 | NHTE | 100.00 % | sin revisar | - | sin audio |  |
| In-Fisherman Bass Hunter 64 (U) [!].z64 | NFHE | 99.92 % | sin revisar | - | sin audio |  |
| Indiana Jones and the Infernal Machine (U) [!].z64 | NIJE | 84.77 % | sin revisar | - | sin audio |  |
| Indy Racing 2000 (U) [!].z64 | NICE | 100.00 % | sin revisar | 60 | 20035 |  |
| International Superstar Soccer 2000 (U) [!].z64 | NISE | 99.91 % | sin revisar | - | sin audio |  |
| International Superstar Soccer 64 (U) [!].z64 | NJPE | 100.00 % | sin revisar | 90 | 42803 |  |
| International Superstar Soccer _98 (U) [!].z64 | NWSE | 100.00 % | sin revisar | - | sin audio |  |
| International Track and Field 2000 (U) [!].z64 | N3HE | 99.65 % | sin revisar | - | sin audio |  |
| Jeopardy! (U) [!].z64 | NJOE | 99.75 % | sin revisar | - | 21153 |  |
| Jeremy McGrath Supercross 2000 (U) [!].z64 | NCOE | 100.00 % | sin revisar | - | sin audio |  |
| Jet Force Gemini (U) [!].z64 | NJFE | 100.00 % | sin revisar | - | sin audio |  |
| John Romero_s Daikatana (U) [!].z64 | NDWE | 100.00 % | sin revisar | - | sin audio |  |
| Ken Griffey Jr._s Slugfest (U) [!].z64 | NKJE | - | sin revisar | - | sin audio |  |
| Killer Instinct Gold (U) (V1.2) [!].z64 | NKIE | 99.90 % | sin revisar | - | sin audio |  |
| King Hill 64 - Extreme Snowboarding (J) [!].v64 | NSBJ | 100.00 % | sin revisar | 30 | 22060 |  |
| Kirby 64 - The Crystal Shards (U) [!].z64 | NK4E | 100.00 % | sin revisar | - | 28715 |  |
| Knife Edge - Nose Gunner (U) [!].z64 | NKEE | 100.00 % | sin revisar | - | sin audio |  |
| Knockout Kings 2000 (U) [!].z64 | NKKE | 97.18 % | sin revisar | - | sin audio |  |
| Kobe Bryant_s NBA Courtside (U) [!].z64 | NNBE | 96.50 % | sin revisar | - | sin audio |  |
| Legend of Zelda, The - Ocarina of Time (U) (V1.2) [!].z64 | CZLE | - | sin revisar | - | sin audio |  |
| LEGO Racers (U) [!].z64 | NLGE | 99.39 % | sin revisar | - | 28883 |  |
| Lode Runner 3-D (U) (!).n64 | NLRE | 99.95 % | sin revisar | 59 | sin audio |  |
| Mace - The Dark Age (U) [!].z64 | NMEE | 100.00 % | sin revisar | 30 | 22109 |  |
| Madden 2000 (U) [!].z64 | NMDE | 99.95 % | sin revisar | 15 | 8382 |  |
| Madden Football 64 (U) [!].z64 | N8ME | 100.00 % | sin revisar | 60 | sin audio |  |
| Madden NFL 2001 (U) [!].z64 | NFLE | 99.91 % | sin revisar | - | sin audio |  |
| Madden NFL 2002 (U) [!].z64 | N2ME | 99.87 % | sin revisar | - | sin audio |  |
| Madden NFL 99 (U) [!].z64 | N9ME | 100.00 % | sin revisar | 15 | 18258 |  |
| Magical Tetris Challenge (U) [!].z64 | NMTE | 100.00 % | sin revisar | - | sin audio |  |
| Major League Baseball Featuring Ken Griffey Jr. (U) [!].z64 | NKGE | - | sin revisar | - | sin audio |  |
| Mario Golf (U) [!].z64 | NMFE | 100.00 % | sin revisar | - | sin audio |  |
| Mario Golf 64 (English).v64 | NMFE | 100.00 % | sin revisar | - | sin audio |  |
| Mario Kart 64 (U) [!].z64 | NKTE | 100.00 % | sin revisar | 30 | 26870 |  |
| Mario Party (U) [!].z64 | CLBE | 99.97 % | sin revisar | 30 | sin audio |  |
| Mario Party 2 (U) [!].z64 | NMWE | 100.00 % | sin revisar | 30 | sin audio |  |
| Mario Party 3 (U) [!].z64 | NMVE | 99.99 % | sin revisar | 30 | sin audio |  |
| Mario Tennis (U) [!].z64 | NM8E | 99.93 % | sin revisar | - | sin audio |  |
| Mega Man 64 (U) [!].z64 | NM6E | 100.00 % | sin revisar | - | 22062 |  |
| Mia Hamm Soccer 64 (U) [!].z64 | NHME | 100.00 % | sin revisar | - | sin audio |  |
| Michael Owens WLS 2000 (E).v64 | NWKX | 99.67 % | sin revisar | - | sin audio |  |
| Mickey_s Speedway USA (U) [!].z64 | NMLE | 100.00 % | sin revisar | - | sin audio |  |
| Micro Machines 64 Turbo (U) [!].z64 | NV3E | 99.95 % | sin revisar | 30 | sin audio |  |
| Midway_s Greatest Arcade Hits Volume 1 (U) [!].z64 | NAIE | 100.00 % | sin revisar | - | sin audio |  |
| Mike Piazza_s Strike Zone (U) [!].z64 | NMBE | 100.00 % | sin revisar | 30 | 22029 |  |
| Milo_s Astro Lanes (U) [!].z64 | NBRE | 100.00 % | sin revisar | - | 44201 |  |
| Mischief Makers (U) [!].z64 | NTME | 100.00 % | sin revisar | - | sin audio |  |
| Mission Impossible (U) [!].z64 | NMIE | 100.00 % | sin revisar | - | sin audio |  |
| Monaco Grand Prix (U) [!].z64 | NMGE | 99.92 % | sin revisar | 9 | sin audio |  |
| Monopoly (U) [!].z64 | NMOE | 100.00 % | sin revisar | - | 4411 |  |
| Monster Truck Madness 64 (U) (!).n64 | NM3E | - | sin revisar | - | sin audio |  |
| Mortal Kombat 4 (U) [!].z64 | NM4E | 100.00 % | sin revisar | - | sin audio |  |
| Mortal Kombat Trilogy (U) (V1.2) [!].z64 | NMKE | 99.62 % | sin revisar | - | sin audio |  |
| MRC - Multi Racing Championship (U) [!].z64 | NMRE | 99.81 % | sin revisar | - | 16129 |  |
| Ms. Pac-Man Maze Madness (U) [!].z64 | NP9E | 100.00 % | sin revisar | - | 11033 |  |
| Mystical Ninja - Starring Goemon (U) [!].z64 | NG5E | 99.46 % | sin revisar | - | sin audio |  |
| N64 1080 Snowboarding (JU).z64 | NTEA | 99.79 % | sin revisar | - | sin audio |  |
| Nagano Olympic Hockey _98 (U) [!].z64 | NHNE | 100.00 % | sin revisar | 30 | 22093 |  |
| Nagano Winter Olympics _98 (U) [!].z64 | NH5E | 99.86 % | sin revisar | 30 | 44219 |  |
| Namco Museum 64 (U) [!].z64 | NNME | 100.00 % | sin revisar | - | sin audio |  |
| NASCAR 2000 (U) [!].z64 | NN2E | - | sin revisar | - | sin audio |  |
| NASCAR 99 (U) [!].z64 | N9CE | - | sin revisar | - | sin audio |  |
| NBA Courtside 2 - Featuring Kobe Bryant (U) [!].z64 | NCKE | 100.00 % | sin revisar | - | sin audio |  |
| NBA Hangtime (U) [!].z64 | NXGE | 100.00 % | sin revisar | - | sin audio |  |
| NBA In the Zone 2000 (U) [!].z64 | NWZE | 100.00 % | sin revisar | - | 44058 |  |
| NBA In the Zone _98 (U) [!].z64 | NBAE | 99.92 % | sin revisar | 30 | 44218 |  |
| NBA In the Zone _99 (U) [!].z64 | NB2E | 100.00 % | sin revisar | 60 | 44230 |  |
| NBA Jam 99 (U) [!].z64 | NB9E | 100.00 % | sin revisar | - | 22069 |  |
| NBA Live 2000 (U) [!].z64 | NNLE | 100.00 % | sin revisar | - | sin audio |  |
| NBA Live 99 (U) [!].z64 | N9BE | 100.00 % | sin revisar | - | sin audio |  |
| NBA Showtime - NBA on NBC (U) [!].z64 | NSOE | 100.00 % | sin revisar | - | sin audio |  |
| New Tetris, The (U) [!].z64 | NRIE | 100.00 % | sin revisar | - | sin audio |  |
| NFL Blitz (U) [!].z64 | NBZE | 100.00 % | sin revisar | - | sin audio |  |
| NFL Blitz - Special Edition (U) [!].z64 | NSZE | 99.96 % | sin revisar | - | sin audio |  |
| NFL Blitz 2000 (U) [!].z64 | NBIE | 100.00 % | sin revisar | - | sin audio |  |
| NFL Blitz 2001 (U) [!].z64 | NFBE | 99.96 % | sin revisar | - | sin audio |  |
| NFL Quarterback Club 2000 (U) [!].z64 | NQBE | 100.00 % | sin revisar | - | sin audio |  |
| NFL Quarterback Club 2001 (U) [!].z64 | NQCE | 100.00 % | sin revisar | - | sin audio |  |
| NFL Quarterback Club 98 (U) [!].z64 | NQ8E | 100.00 % | sin revisar | - | 22068 |  |
| NFL Quarterback Club 99 (U) [!].z64 | NQ9E | 100.00 % | sin revisar | - | sin audio |  |
| NHL 99 (U) [!].z64 | N9HE | 100.00 % | sin revisar | - | sin audio |  |
| NHL Blades of Steel _99 (U) [!].z64 | NHOE | 100.00 % | sin revisar | 60 | sin audio |  |
| NHL Breakaway 98 (U) [!].z64 | NHLE | 100.00 % | sin revisar | - | sin audio |  |
| NHL Breakaway 99 (U) [!].z64 | NH9E | 99.96 % | sin revisar | - | sin audio |  |
| Nightmare Creatures (U) [!].z64 | NNCE | 100.00 % | sin revisar | - | sin audio |  |
| Nuclear Strike 64 (U) [!].z64 | NCEE | 100.00 % | sin revisar | - | 4412 |  |
| Off Road Challenge (U) [!].z64 | NOFE | 100.00 % | sin revisar | 60 | sin audio |  |
| Ogre Battle 64 - Person of Lordly Caliber (U) [!].z64 | NOBE | 99.97 % | sin revisar | - | sin audio |  |
| Olympic Hockey Nagano _98 (U) [!].v64 | NHNE | 100.00 % | sin revisar | 30 | 22104 |  |
| Paper Mario (U) [!].z64 | NMQE | 99.92 % | sin revisar | - | sin audio |  |
| Paperboy (U) [!].z64 | NYPE | 93.23 % | sin revisar | - | 28837 |  |
| Penny Racers (U) [!].z64 | NCRE | 99.85 % | sin revisar | 3 | sin audio |  |
| Perfect Dark (U) (V1.1) [!].z64 | NPDE | 100.00 % | sin revisar | - | sin audio |  |
| PGA European Tour (U) [!].z64 | NEAE | 100.00 % | sin revisar | - | 22156 |  |
| Pilotwings 64 (U) [!].z64 | NPWE | 100.00 % | sin revisar | 60 | 22102 |  |
| Pokemon Puzzle League (U) [!].z64 | NPNE | 100.00 % | sin revisar | - | sin audio |  |
| Pokemon Snap (U) [!].z64 | NPFE | 100.00 % | sin revisar | - | 5243 |  |
| Pokemon Stadium (U) [!].z64 | NPOE | 96.24 % | sin revisar | - | sin audio |  |
| Pokemon Stadium 2 (U) [!].z64 | NP3E | 87.81 % | sin revisar | - | sin audio |  |
| Polaris Sno Cross (U) [!].z64 | NPXE | 100.00 % | sin revisar | - | sin audio |  |
| Power Rangers - Lightspeed Rescue (U) [!].z64 | NPUE | 100.00 % | sin revisar | - | sin audio |  |
| Powerpuff Girls, The - Chemical X-traction (U) [!].z64 | NPQE | 100.00 % | sin revisar | - | 44223 |  |
| Quake 2 (U) (!).n64 | NQ2E | 100.00 % | sin revisar | - | sin audio |  |
| Quake 64 (U) [!].z64 | NQKE | 100.00 % | sin revisar | 30 | 22100 |  |
| Quake II (U) [!].z64 | NQ2E | 100.00 % | sin revisar | - | sin audio |  |
| Quest 64 (U) [!].z64 | NETE | 100.00 % | sin revisar | - | sin audio |  |
| Rally Challenge 2000 (U) [!].z64 | NWQE | 100.00 % | sin revisar | - | sin audio |  |
| Rampage - World Tour (U) (!).n64 | NRPE | 100.00 % | sin revisar | 60 | sin audio |  |
| Rampage 2 - Universal Tour (U) [!].z64 | N2PE | 100.00 % | sin revisar | - | sin audio |  |
| Rat Attack (U) [!].z64 | NRTE | 99.89 % | sin revisar | - | 22034 |  |
| Rayman 2 - The Great Escape (U) (!).n64 | NY2E | 100.00 % | sin revisar | 4 | 20649 |  |
| Razor Freestyle Scooter (U) [!].z64 | NFQE | 100.00 % | sin revisar | - | sin audio |  |
| Re-Volt (U) (!).n64 | NRVE | 65.93 % | sin revisar | - | sin audio |  |
| Ready 2 Rumble Boxing (U) [!].z64 | NRDE | 100.00 % | sin revisar | 60 | sin audio |  |
| Ready 2 Rumble Boxing Round 2 (U) [!].z64 | N22E | 100.00 % | sin revisar | 30 | sin audio |  |
| Resident Evil 2 (U) [!].z64 | NREE | 99.91 % | sin revisar | 80 | 22063 |  |
| Road Rash 64 (U) [!].z64 | NROE | 100.00 % | sin revisar | - | sin audio |  |
| Roadsters (U) [!].z64 | NRRE | 99.68 % | sin revisar | 4 | 3564 |  |
| Robotron 64 (U) [!].z64 | NRXE | 100.00 % | sin revisar | - | sin audio |  |
| Rocket - Robot on Wheels (U) [!].z64 | NSUE | 100.00 % | sin revisar | 30 | sin audio |  |
| RR64 - Ridge Racer 64 (U) [!].z64 | NRZE | 100.00 % | sin revisar | - | 22111 |  |
| Rugrats - Scavenger Hunt (U) [!].z64 | NRGE | 99.86 % | sin revisar | 20 | sin audio |  |
| Rugrats in Paris - The Movie (U) [!].z64 | NRKE | 99.90 % | sin revisar | - | sin audio |  |
| Rush 2 - Extreme Racing USA (U) [!].z64 | NR2E | 99.74 % | sin revisar | - | sin audio |  |
| S.C.A.R.S. (U) [!].z64 | NCSE | 100.00 % | sin revisar | - | sin audio |  |
| San Francisco Rush 2049 (U) [!].z64 | NRUE | 98.97 % | sin revisar | - | sin audio |  |
| Scooby-Doo - Classic Creep Capers (U) [!].z64 | NSYE | 100.00 % | sin revisar | - | 22023 |  |
| Shadow Man (U) [!].z64 | NSDE | 96.63 % | sin revisar | - | sin audio |  |
| Shadowgate 64 - Trials of the Four Towers (U) [!].z64 | NSGE | 100.00 % | sin revisar | - | sin audio |  |
| Sim City 2000 (J) [!].v64 | NS2J | 100.00 % | sin revisar | 30 | 44169 |  |
| Snowboard Kids (U) [!].z64 | NSKE | 100.00 % | sin revisar | - | sin audio |  |
| Snowboard Kids 2 (U) [!].z64 | NK2E | 100.00 % | sin revisar | - | sin audio |  |
| South Park (U) [!].z64 | NDTE | 62.18 % | sin revisar | - | sin audio |  |
| South Park - Chef_s Luv Shack (U) (!).n64 | NCYE | 100.00 % | sin revisar | - | sin audio |  |
| South Park Rally (U) [!].z64 | NPRE | 100.00 % | sin revisar | - | 4092 |  |
| Space Invaders (U) (!).n64 | NIVE | 100.00 % | sin revisar | - | 22026 |  |
| Spacestation Silicon Valley (U) [!].z64 | NSVE | 99.88 % | sin revisar | - | 32076 |  |
| Spider-Man (U) [!].z64 | NSLE | 100.00 % | sin revisar | - | sin audio |  |
| Star Fox 64 (U) [!].z64 | NFXE | 100.00 % | sin revisar | 30 | 32071 |  |
| Star Soldier Vanishing Earth (U) [!].z64 | NS6E | 100.00 % | sin revisar | 40 | 31651 |  |
| Star Wars - Episode 1 - Racer (U) (!).n64 | NEPE | 100.00 % | sin revisar | - | sin audio |  |
| Star Wars - Rogue Squadron (U) (!).n64 | NRSE | 99.84 % | sin revisar | - | sin audio |  |
| Star Wars - Shadows of the Empire (U) (V1.2) [!].z64 | NSWE | 100.00 % | sin revisar | 60 | 22160 |  |
| Star Wars Episode I - Battle for Naboo (U) [!].z64 | NNAE | 83.70 % | sin revisar | - | sin audio |  |
| Star Wars Episode I - Racer (U) [!].z64 | NEPE | 100.00 % | sin revisar | - | sin audio |  |
| StarCraft 64 (U) [!].z64 | NSQE | 100.00 % | sin revisar | - | sin audio |  |
| Starshot - Space Circus Fever (U) [!].z64 | NSCE | 99.77 % | sin revisar | - | sin audio |  |
| Super Bowling 64 (U) [!].z64 | NBWE | 100.00 % | sin revisar | - | 22172 |  |
| Super Mario 64 (USA).z64 | NSME | 100.00 % | sin revisar | 30 | 32075 |  |
| Super Smash Bros. (U) [!].z64 | NALE | 100.00 % | sin revisar | - | 31988 |  |
| Supercross 2000 (U) [!].z64 | NSXE | 100.00 % | sin revisar | - | sin audio |  |
| Superman (U) (M3) [!].z64 | NSPE | 100.00 % | sin revisar | 60 | 22098 |  |
| Tetrisphere (U) [!].z64 | NTPE | 100.00 % | sin revisar | - | 44228 |  |
| The Legend of Zelda Ocarina of Time Master Quest.v64 | NZLE | - | sin revisar | - | sin audio |  |
| The New Tetris (U) (!).n64 | NRIE | 100.00 % | sin revisar | - | sin audio |  |
| Tigger_s Honey Hunt (U) [!].z64 | NT9E | 100.00 % | sin revisar | - | sin audio |  |
| Tom and Jerry in Fists of Furry (U) [!].z64 | NTJE | 100.00 % | sin revisar | - | 29515 |  |
| Tom Clancy_s Rainbow Six (U) [!].z64 | NR6E | 100.00 % | sin revisar | - | sin audio |  |
| Tonic Trouble (U) (V1.1) [!].z64 | NTTE | 100.00 % | sin revisar | - | sin audio |  |
| Tony Hawk_s Pro Skater 2 (U) [!].z64 | NTQE | 100.00 % | sin revisar | - | sin audio |  |
| Tony Hawk_s Pro Skater 3 (U).z64 | N3TE | 100.00 % | sin revisar | - | sin audio |  |
| Top Gear Hyper-Bike (U) (!).n64 | NGBE | 99.91 % | sin revisar | 30 | sin audio |  |
| Top Gear Overdrive (U) [!].z64 | NRCE | 100.00 % | sin revisar | 60 | sin audio |  |
| Top Gear Rally (U) [!].z64 | NGRE | 100.00 % | sin revisar | 30 | sin audio |  |
| Top Gear Rally 2 (U) [!].z64 | NL2E | 100.00 % | sin revisar | - | sin audio |  |
| Toy Story 2 (U) [!].z64 | NTHE | 100.00 % | sin revisar | - | sin audio |  |
| Transformers - Beast Wars Transmetal (U) [!].v64 | NOHE | 100.00 % | sin revisar | 30 | 22112 |  |
| Triple Play 2000 (U) [!].z64 | N3PE | 100.00 % | sin revisar | 13 | sin audio |  |
| Turok - Dinosaur Hunter (U) (V1.2) [!].z64 | NTUE | 100.00 % | sin revisar | - | 22069 |  |
| Turok 2 - Seeds of Evil (U) (!).n64 | NT2E | 70.81 % | sin revisar | - | sin audio |  |
| Turok 3 - Shadow of Oblivion (U) [!].n64 | NTKE | 64.58 % | sin revisar | - | sin audio |  |
| Twisted Edge Extreme Snowboarding (U) [!].z64 | NSBE | 100.00 % | sin revisar | 30 | 22061 |  |
| V-Rally Edition 99 (U) (!).n64 | NVLE | 100.00 % | sin revisar | - | sin audio |  |
| Vigilante 8 (U) (!).n64 | NV8E | 100.00 % | sin revisar | - | sin audio |  |
| Vigilante 8 - 2nd Offense (U) [!].v64 | NVGE | 100.00 % | sin revisar | - | sin audio |  |
| Virtual Pool 64 (U) [!].z64 | NVRE | 100.00 % | sin revisar | - | sin audio |  |
| Waialae Country Club-True Golf Classics (U) [!].z64 | NWLE | 100.00 % | sin revisar | - | sin audio |  |
| War Gods (U) [!].z64 | NWAE | 100.00 % | sin revisar | - | sin audio |  |
| Wave Race 64 (U) (V1.1) (!).n64 | NWRE | 99.47 % | sin revisar | - | sin audio |  |
| Wayne Gretzky_s 3D Hockey _98 (U) [!].z64 | NW8E | 100.00 % | sin revisar | - | sin audio |  |
| WCW Backstage Assault (U) [!].z64 | NWVE | 87.60 % | sin revisar | - | sin audio |  |
| WCW Mayhem (U) [!].z64 | NWME | 88.97 % | sin revisar | - | sin audio |  |
| WCW vs. nWo - World Tour (U) (V1.1) [!].z64 | NWNE | 100.00 % | sin revisar | - | 22099 |  |
| WCW-nWo Revenge (U) [!].z64 | NW2E | 100.00 % | sin revisar | - | sin audio |  |
| Wetrix (U) [!].z64 | NWTE | 100.00 % | sin revisar | - | 22089 |  |
| Wheel of Fortune (U) [!].z64 | NWFE | 100.00 % | sin revisar | - | sin audio |  |
| WinBack - Covert Operations (U) (!).n64 | NWDE | 100.00 % | sin revisar | - | 22116 |  |
| Wipeout 64 (U) [!].z64 | NWPE | 99.71 % | sin revisar | - | sin audio |  |
| World Cup 98 (U) [!].z64 | N8WE | 100.00 % | sin revisar | - | sin audio |  |
| World Driver Championship (U) [!].z64 | NWOE | 100.00 % | sin revisar | - | sin audio |  |
| World is Not Enough, The (U) [!].z64 | NO7E | 99.16 % | sin revisar | - | sin audio |  |
| Worms - Armageddon (U) (!).n64 | NADE | 100.00 % | sin revisar | - | 22029 |  |
| WWF - War Zone (U) [!].z64 | NWWE | 100.00 % | sin revisar | - | sin audio |  |
| WWF Attitude (U) [!].z64 | NTIE | 99.97 % | sin revisar | - | sin audio |  |
| WWF No Mercy (U) [!].z64 | NW4E | 100.00 % | sin revisar | - | 30590 |  |
| WWF WrestleMania 2000 (U) (!).n64 | NWXE | 100.00 % | sin revisar | - | 29123 |  |
| Xena Warrior Princess - Talisman of Fate (U) [!].z64 | NXFE | 100.00 % | sin revisar | - | sin audio |  |
| Yoshi_s Story (U) [!].z64 | NYSE | 100.00 % | sin revisar | - | sin audio |  |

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
