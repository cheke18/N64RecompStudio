# Compatibilidad de los APK del catalogo

Generado por `scripts/probar_apks_tablet.py` el 2026-12-01 13:12 en SM-X520 (Android 16).

**Que se comprueba:** cada APK se instala, se abre 8 segundos sin tocar nada, se lee su `logcat` y se desinstala. No prueba que el juego se pueda jugar: solo que arranca, si se cierra y que dibuja en ese tiempo.

- ROM del catalogo: 292. APK compilados: 292 (4.31 GB en `build/Release/apk_out`). Probados en el dispositivo: 292.

| Resultado | Juegos |
|---|---|
| abierta sin fotogramas | 98 |
| imagen corrupta (ruido) | 71 |
| imagen 2D | 54 |
| dibuja, pantalla negra | 37 |
| 3D | 32 |

- **3D**: transforma vertices y la imagen no esta en negro. **imagen 2D**: se ve algo sin geometria 3D todavia (logotipos, pantallas fijas).
- **se cierra**: el proceso muere o un hilo del juego se detiene por un fallo. **fallo del juego**: se detiene el hilo principal y la app queda abierta.
- **imagen corrupta (ruido)**: la pantalla muestra memoria sin inicializar (el juego aun no ha dibujado nada util).
- **dibuja, pantalla negra**: envia cuadros pero a los 8 segundos la imagen esta en negro (puede ser una carga o un fundido).
- **abierta sin fotogramas**: sigue abierta pero el juego no ha enviado ninguna lista grafica (el port muestra su pantalla de arranque, con una barra).
- *Cobertura*: funciones del juego que en el APK estan en C, en el runtime, interpretadas o son de hardware sin efecto en Android.
- *FPS*: cuadros del juego por segundo en la ultima medida (a los 5 s).

**Cierres:** 0 juegos se cerraron o se detuvieron por un fallo de memoria en esos 8 segundos.

**Limites de la prueba:** 8 segundos sin tocar nada no bastan para llegar al menu de muchos juegos, y la prueba no ve el audio ni el control. El resultado es el de una sola ejecucion. Una vez, `Command and Conquer 3D` se cerro y en dos pruebas siguientes no; el resto no cambio entre pasadas. Si Google Play Protect muestra su dialogo en la tablet, las instalaciones se quedan esperando una respuesta: el script se detiene y se reanuda donde estaba.

| ROM | APK | Cobertura | Resultado | FPS | MB | Notas |
|---|---|---|---|---|---|---|
| 007 - GoldenEye.v64 | NGEE_2.apk | 99.95 % | 3D | 9 | 15.5 |  |
| A Bug_s Life (U) [!].z64 | NBYE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 13.1 | sin audio en esos segundos |
| Aerofighter_s Assault (U) [!].z64 | NERE.apk | 100.00 % | 3D | 42 | 8.4 |  |
| AeroGauge (U) [!].z64 | NAGE.apk | 100.00 % | imagen 2D | 23 | 5.5 |  |
| Aidyn Chronicles - The First Mage (U) [!].z64 | NAYE.apk | 100.00 % | abierta sin fotogramas | 0 | 32.6 |  |
| Armorines - Project S.W.A.R.M. (U) [!].z64 | NARE.apk | 65.50 % | abierta sin fotogramas | 0 | 14.8 | sin audio en esos segundos |
| Army Men - Air Combat (U) [!].z64 | NACE.apk | 100.00 % | abierta sin fotogramas | 0 | 8.0 |  |
| Army Men - Sarge_s Heroes (U) [!].z64 | NAME.apk | 100.00 % | abierta sin fotogramas | 0 | 8.0 | sin audio en esos segundos |
| Army Men - Sarge_s Heroes 2 (U) [!].z64 | N32E.apk | 100.00 % | abierta sin fotogramas | 0 | 7.7 | sin audio en esos segundos |
| Asteroids Hyper 64 (U) [!].z64 | NAHE.apk | 100.00 % | abierta sin fotogramas | 0 | 7.8 | sin audio en esos segundos |
| Automobili Lamborghini (U) [!].z64 | NLCE.apk | 100.00 % | imagen 2D | 4 | 4.9 |  |
| Banjo-Kazooie (U) [!].z64 | NBKE.apk | 100.00 % | 3D | 28 | 21.1 |  |
| Banjo-Tooie (U) [!].z64 | NB7E.apk | 100.00 % | 3D | 18 | 34.6 |  |
| Bassmasters 2000 (U) (!).n64 | NB4E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 11.2 |  |
| Batman Beyond - Return of the Joker (U) [!].z64 | NJQE.apk | 100.00 % | abierta sin fotogramas | 0 | 8.2 | sin audio en esos segundos |
| BattleTanx (U) [!].z64 | NBXE.apk | 100.00 % | imagen 2D | 26 | 7.7 |  |
| BattleTanx - Global Assault (U) (!).n64 | NBQE.apk | 100.00 % | abierta sin fotogramas | 0 | 7.5 |  |
| Battlezone - Rise of the Black Dogs (U) (!).n64 | NZOE.apk | 98.28 % | abierta sin fotogramas | 0 | 13.2 | sin audio en esos segundos |
| Beetle Adventure Racing! (U) [!].z64 | NNSE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.5 | sin audio en esos segundos |
| Big Mountain 2000 (U) [!].z64 | NMUE.apk | 100.00 % | imagen 2D | 19 | 8.3 |  |
| Bio F.R.E.A.K.S. (U) [!].z64 | NBFE.apk | 100.00 % | imagen 2D | 28 | 15.6 |  |
| Blast Corps (U) (V1.1) [!].z64 | NBCE.apk | 100.00 % | 3D | 57 | 10.4 |  |
| Blues Brothers 2000 (U) [!].z64 | NBPE.apk | 100.00 % | dibuja, pantalla negra | 0 | 16.9 | sin audio en esos segundos |
| Body Harvest (U) [!].z64 | NBHE.apk | 100.00 % | abierta sin fotogramas | 0 | 13.1 | sin audio en esos segundos |
| Bomberman 64 (U) [!].z64 | NBME.apk | 100.00 % | abierta sin fotogramas | 0 | 7.8 | sin audio en esos segundos |
| Bomberman 64 - The Second Attack! (U) [!].z64 | NBVE.apk | 100.00 % | abierta sin fotogramas | 0 | 13.8 | sin audio en esos segundos |
| Bomberman Hero (U) [!].z64 | NBDE.apk | 99.98 % | imagen corrupta (ruido) | 0 | 13.8 | sin audio en esos segundos |
| Bottom of the 9th (U) (!).n64 | NBOE.apk | 100.00 % | abierta sin fotogramas | 0 | 16.3 | sin audio en esos segundos |
| Brunswick Circuit Pro Bowling (U) [!].z64 | NOWE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.9 | sin audio en esos segundos |
| Buck Bumble (U) [!].z64 | NBLE.apk | 100.00 % | imagen 2D | 57 | 8.0 |  |
| Bust-A-Move 2 - Arcade Edition (U) [!].z64 | NBUE.apk | 100.00 % | imagen 2D | 58 | 8.7 |  |
| Bust-A-Move _99 (U) [!].z64 | NB3E.apk | 99.89 % | imagen corrupta (ruido) | 0 | 8.2 | sin audio en esos segundos |
| California Speed (U) [!].z64 | NCLE.apk | 95.68 % | imagen corrupta (ruido) | 0 | 16.1 | sin audio en esos segundos |
| Carmageddon 64 (U) [!].z64 | NCDE.apk | 100.00 % | imagen 2D | 60 | 14.1 | sin audio en esos segundos |
| Castlevania - Legacy of Darkness (U) [!].z64 | ND4E.apk | 100.00 % | dibuja, pantalla negra | 30 | 18.5 |  |
| Chameleon Twist (U) (!).n64 | NCTE.apk | 99.95 % | abierta sin fotogramas | 0 | 9.2 | sin audio en esos segundos |
| Chameleon Twist 2 (U) (!).n64 | N2VE.apk | 100.00 % | abierta sin fotogramas | 0 | 8.9 | sin audio en esos segundos |
| Charlie Blast_s Territory (U) [!].z64 | NCBE.apk | 99.89 % | imagen 2D | 20 | 2.7 |  |
| Chopper Attack (U) [!].z64 | NCHE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 7.9 |  |
| Clay Fighter - Sculptor_s Cut (U) [!].z64 | NC2E.apk | 100.00 % | imagen 2D | 0 | 16.0 |  |
| Clay Fighter 63 1-3 (U) [!].z64 | NCFE.apk | 100.00 % | 3D | 59 | 13.2 | sin audio en esos segundos |
| Command & Conquer (U) [!].z64 | NCCE.apk | 94.58 % | imagen corrupta (ruido) | 0 | 16.0 |  |
| Command and Conquer 3D (U) (!).n64 | NCCE_2.apk | 94.58 % | imagen corrupta (ruido) | 0 | 16.0 |  |
| Conker_s Bad Fur Day (U) [!].z64 | NFUE.apk | 100.00 % | abierta sin fotogramas | 0 | 60.2 | sin audio en esos segundos |
| Cruis_n Exotica (U) [!].z64 | NXOE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 15.7 |  |
| Cruis_n USA (U) (V1.2) [!].z64 | NCUE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 6.3 | sin audio en esos segundos |
| Cruis_n World (U) [!].z64 | NCWE.apk | 100.00 % | abierta sin fotogramas | 0 | 13.7 | sin audio en esos segundos |
| CyberTiger (U) [!].z64 | NT4E.apk | 100.00 % | imagen 2D | 1 | 15.9 |  |
| Dark Rift (U) [!].z64 | NDKE.apk | 100.00 % | imagen 2D | 80 | 9.3 | sin audio en esos segundos |
| Deadly Arts (U) [!].z64 | NGAE.apk | 99.96 % | imagen corrupta (ruido) | 0 | 11.6 |  |
| Destruction Derby 64 (U) (!).n64 | NDEE.apk | 100.00 % | dibuja, pantalla negra | 60 | 12.6 |  |
| Diddy Kong Racing (U) (M2) (V1.1) [!].z64 | NDYE.apk | 100.00 % | dibuja, pantalla negra | 28 | 13.5 |  |
| Disney_s Donald Duck - Goin_ Quackers (U) [!].z64 | NDQE.apk | 100.00 % | abierta sin fotogramas | 0 | 14.6 | sin audio en esos segundos |
| Disney_s Tarzan (U) [!].z64 | NTAE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 16.8 |  |
| Donkey Kong 64 (U) [!].z64 | NDOE.apk | 100.00 % | 3D | 28 | 33.1 |  |
| Doom 64 (U) [!].z64 | NDME.apk | 100.00 % | imagen 2D | 1 | 8.9 |  |
| DOOM64.V64 | NDME_2.apk | 100.00 % | imagen 2D | 1 | 10.7 |  |
| Dr. Mario 64 (U) [!].z64 | NN6E.apk | 100.00 % | abierta sin fotogramas | 0 | 5.0 | sin audio en esos segundos |
| Dual Heroes (U) [!].z64 | NDHE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 10.9 |  |
| Duck Dodgers Starring Daffy Duck (U) [!].z64 | NDUE.apk | 100.00 % | 3D | 41 | 14.3 |  |
| Duke Nukem 64 (U) [!].z64 | NDNE.apk | 100.00 % | imagen 2D | 29 | 9.7 | sin audio en esos segundos |
| Earthworm Jim 3D (U) [!].z64 | NJME.apk | 100.00 % | imagen corrupta (ruido) | 0 | 13.7 | sin audio en esos segundos |
| ECW Hardcore Revolution (U) [!].z64 | NWIE.apk | 99.97 % | imagen corrupta (ruido) | 0 | 33.6 | sin audio en esos segundos |
| Elmo_s Letter Adventure (U) [!].z64 | NELE.apk | 99.80 % | imagen 2D | 60 | 7.4 |  |
| Elmo_s Number Journey (U) [!].z64 | NENE.apk | 99.81 % | imagen 2D | 60 | 7.9 |  |
| Excitebike 64 (U) (!).n64 | NMXE.apk | 99.94 % | imagen corrupta (ruido) | 0 | 18.2 | sin audio en esos segundos |
| Extreme-G (U) [!].z64 | NEGE.apk | 99.64 % | imagen corrupta (ruido) | 0 | 9.1 | sin audio en esos segundos |
| Extreme-G XG2 (U) [!].z64 | NG2E.apk | 98.80 % | imagen 2D | 28 | 13.7 |  |
| F-1 Pole Position 64 (U) [!].z64 | NHGE.apk | 100.00 % | abierta sin fotogramas | 0 | 8.7 | sin audio en esos segundos |
| F-1 World Grand Prix (U) [!].z64 | NFWE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 10.5 | sin audio en esos segundos |
| F-Zero X (U) [!].z64 | CFZE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 16.3 | sin audio en esos segundos |
| F1_World_Grand_Prix2(E).v64 | NF2P.apk | 100.00 % | imagen corrupta (ruido) | 0 | 10.9 | sin audio en esos segundos |
| FIFA - Road to World Cup 98 (U) [!].z64 | N8IE.apk | 100.00 % | dibuja, pantalla negra | 0 | 14.7 | sin audio en esos segundos |
| FIFA 99 (U) [!].z64 | N9FE.apk | 100.00 % | dibuja, pantalla negra | 2 | 16.6 | sin audio en esos segundos |
| FIFA Soccer 64 (U) (M3) [!].z64 | N7IE.apk | 99.97 % | dibuja, pantalla negra | 1 | 9.8 | sin audio en esos segundos |
| Fighter_s Destiny (U) [!].z64 | NKAE.apk | 100.00 % | abierta sin fotogramas | 0 | 11.6 | sin audio en esos segundos |
| Fighter_s Destiny 2 (U) [!].z64 | NFGE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 14.4 | sin audio en esos segundos |
| Fighting Force 64 (U) [!].z64 | NFFE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.2 | sin audio en esos segundos |
| Flying Dragon (U) [!].z64 | NFDE.apk | 99.92 % | dibuja, pantalla negra | 95 | 12.7 |  |
| Forsaken 64 (U) [!].z64 | NFOE.apk | 100.00 % | dibuja, pantalla negra | 29 | 8.3 |  |
| Fox Sports College Hoops _99 (U) [!].z64 | NF9E.apk | 100.00 % | dibuja, pantalla negra | 56 | 12.4 |  |
| Gauntlet Legends (U) (!).n64 | NGXE.apk | 99.85 % | abierta sin fotogramas | 0 | 16.6 | sin audio en esos segundos |
| Gex 3 - Deep Cover Gecko (U) [!].z64 | NX3E.apk | 100.00 % | imagen 2D | 0 | 33.2 | sin audio en esos segundos |
| Gex 64 - Enter the Gecko (U) (!).n64 | NX2E.apk | 100.00 % | dibuja, pantalla negra | 0 | 18.1 |  |
| Glover (U) [!].z64 | NGVE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 8.6 | sin audio en esos segundos |
| Goemon_s Great Adventure (U) [!].z64 | NGME.apk | 99.44 % | imagen 2D | 0 | 15.6 | sin audio en esos segundos |
| Golden Nugget 64 (U) [!].z64 | NGNE.apk | 100.00 % | dibuja, pantalla negra | 0 | 8.8 |  |
| GoldenEye 007 (U) [!].z64 | NGEE.apk | 99.95 % | 3D | 9 | 14.3 |  |
| GT 64 Championship Edition (U) [!].z64 | NGCE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 7.4 |  |
| Harvest Moon 64 (U) [!].z64 | NYWE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 9.4 | sin audio en esos segundos |
| Hercules - The Legendary Journeys (U) [!].z64 | NHCE.apk | 100.00 % | imagen 2D | 59 | 17.1 |  |
| Hexen (U) [!].z64 | NHXE.apk | 97.80 % | abierta sin fotogramas | 0 | 8.8 |  |
| Hey You, Pikachu! (U) [!].z64 | NPGE.apk | 100.00 % | dibuja, pantalla negra | 56 | 11.5 |  |
| Hot Wheels Turbo Racing (U) [!].z64 | NHWE.apk | 100.00 % | abierta sin fotogramas | 0 | 13.4 |  |
| Hybrid Heaven (U) [!].z64 | NHVE.apk | 98.04 % | 3D | 48 | 13.2 |  |
| Hydro Thunder (U) [!].z64 | NHTE.apk | 100.00 % | abierta sin fotogramas | 0 | 21.9 |  |
| In-Fisherman Bass Hunter 64 (U) [!].z64 | NFHE.apk | 99.92 % | abierta sin fotogramas | 0 | 5.1 |  |
| Indiana Jones and the Infernal Machine (U) [!].z64 | NIJE.apk | 84.77 % | abierta sin fotogramas | 0 | 28.8 | sin audio en esos segundos |
| Indy Racing 2000 (U) [!].z64 | NICE.apk | 100.00 % | 3D | 37 | 11.7 |  |
| International Superstar Soccer 2000 (U) [!].z64 | NISE.apk | 99.91 % | dibuja, pantalla negra | 0 | 18.1 | sin audio en esos segundos |
| International Superstar Soccer 64 (U) [!].z64 | NJPE.apk | 100.00 % | imagen 2D | 65 | 11.2 |  |
| International Superstar Soccer _98 (U) [!].z64 | NWSE.apk | 100.00 % | dibuja, pantalla negra | 4 | 14.3 | sin audio en esos segundos |
| International Track and Field 2000 (U) [!].z64 | N3HE.apk | 99.65 % | abierta sin fotogramas | 0 | 10.5 | sin audio en esos segundos / sin gancho osViSetEvent |
| Jeopardy! (U) [!].z64 | NJOE.apk | 99.75 % | imagen corrupta (ruido) | 0 | 3.7 |  |
| Jeremy McGrath Supercross 2000 (U) [!].z64 | NCOE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.3 | sin audio en esos segundos |
| Jet Force Gemini (U) [!].z64 | NJFE.apk | 100.00 % | abierta sin fotogramas | 0 | 31.6 | sin audio en esos segundos |
| John Romero_s Daikatana (U) [!].z64 | NDWE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.5 | sin audio en esos segundos |
| Ken Griffey Jr._s Slugfest (U) [!].z64 | NKJE.apk | 99.94 % | imagen 2D | 0 | 16.7 | sin audio en esos segundos / sin gancho osViSetEvent |
| Killer Instinct Gold (U) (V1.2) [!].z64 | NKIE.apk | 99.90 % | abierta sin fotogramas | 0 | 13.6 | sin audio en esos segundos |
| King Hill 64 - Extreme Snowboarding (J) [!].v64 | NSBJ.apk | 100.00 % | 3D | 28 | 12.6 |  |
| Kirby 64 - The Crystal Shards (U) [!].z64 | NK4E.apk | 100.00 % | imagen 2D | 27 | 19.5 |  |
| Knife Edge - Nose Gunner (U) [!].z64 | NKEE.apk | 100.00 % | abierta sin fotogramas | 0 | 7.1 | sin audio en esos segundos |
| Knockout Kings 2000 (U) [!].z64 | NKKE.apk | 97.18 % | abierta sin fotogramas | 0 | 14.6 | sin audio en esos segundos |
| Kobe Bryant_s NBA Courtside (U) [!].z64 | NNBE.apk | 96.50 % | abierta sin fotogramas | 0 | 12.7 | sin audio en esos segundos / sin gancho osViSetEvent |
| Legend of Zelda, The - Ocarina of Time (U) (V1.2) [!].z64 | CZLE.apk | 100.00 % | 3D | 48 | 37.7 |  |
| LEGO Racers (U) [!].z64 | NLGE.apk | 99.39 % | abierta sin fotogramas | 0 | 15.3 |  |
| Lode Runner 3-D (U) (!).n64 | NLRE.apk | 99.95 % | 3D | 56 | 8.7 |  |
| Mace - The Dark Age (U) [!].z64 | NMEE.apk | 100.00 % | 3D | 28 | 12.8 |  |
| Madden 2000 (U) [!].z64 | NMDE.apk | 99.95 % | imagen 2D | 13 | 14.4 |  |
| Madden Football 64 (U) [!].z64 | N8ME.apk | 100.00 % | 3D | 60 | 13.4 | sin audio en esos segundos |
| Madden NFL 2001 (U) [!].z64 | NFLE.apk | 99.91 % | abierta sin fotogramas | 0 | 14.2 | sin audio en esos segundos |
| Madden NFL 2002 (U) [!].z64 | N2ME.apk | 99.87 % | abierta sin fotogramas | 0 | 14.3 | sin audio en esos segundos |
| Madden NFL 99 (U) [!].z64 | N9ME.apk | 100.00 % | 3D | 51 | 13.2 |  |
| Magical Tetris Challenge (U) [!].z64 | NMTE.apk | 100.00 % | dibuja, pantalla negra | 34 | 13.2 |  |
| Major League Baseball Featuring Ken Griffey Jr. (U) [!].z64 | NKGE.apk | 99.95 % | abierta sin fotogramas | 0 | 16.5 | sin audio en esos segundos / sin gancho osViSetEvent |
| Mario Golf (U) [!].z64 | NMFE.apk | 100.00 % | abierta sin fotogramas | 0 | 21.2 | sin audio en esos segundos |
| Mario Golf 64 (English).v64 | NMFE_2.apk | 100.00 % | abierta sin fotogramas | 0 | 21.2 | sin audio en esos segundos |
| Mario Kart 64 (U) [!].z64 | NKTE.apk | 100.00 % | dibuja, pantalla negra | 5 | 12.9 |  |
| Mario Party (U) [!].z64 | CLBE.apk | 99.97 % | imagen corrupta (ruido) | 30 | 28.2 | sin audio en esos segundos |
| Mario Party 2 (U) [!].z64 | NMWE.apk | 100.00 % | dibuja, pantalla negra | 30 | 32.5 | sin audio en esos segundos |
| Mario Party 3 (U) [!].z64 | NMVE.apk | 99.99 % | abierta sin fotogramas | 29 | 36.4 | sin audio en esos segundos |
| Mario Tennis (U) [!].z64 | NM8E.apk | 99.93 % | abierta sin fotogramas | 0 | 16.3 | sin audio en esos segundos |
| Mega Man 64 (U) [!].z64 | NM6E.apk | 100.00 % | abierta sin fotogramas | 0 | 35.2 |  |
| Mia Hamm Soccer 64 (U) [!].z64 | NHME.apk | 100.00 % | abierta sin fotogramas | 0 | 15.7 | sin audio en esos segundos |
| Michael Owens WLS 2000 (E).v64 | NWKX.apk | 99.67 % | abierta sin fotogramas | 0 | 13.9 | sin audio en esos segundos |
| Mickey_s Speedway USA (U) [!].z64 | NMLE.apk | 100.00 % | abierta sin fotogramas | 0 | 24.3 | sin audio en esos segundos |
| Micro Machines 64 Turbo (U) [!].z64 | NV3E.apk | 99.95 % | imagen 2D | 30 | 8.5 |  |
| Midway_s Greatest Arcade Hits Volume 1 (U) [!].z64 | NAIE.apk | 100.00 % | abierta sin fotogramas | 0 | 3.7 | sin audio en esos segundos / sin gancho osViSetEvent |
| Mike Piazza_s Strike Zone (U) [!].z64 | NMBE.apk | 100.00 % | imagen 2D | 29 | 8.7 |  |
| Milo_s Astro Lanes (U) [!].z64 | NBRE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 8.6 |  |
| Mischief Makers (U) [!].z64 | NTME.apk | 100.00 % | abierta sin fotogramas | 0 | 11.7 | sin audio en esos segundos |
| Mission Impossible (U) [!].z64 | NMIE.apk | 100.00 % | abierta sin fotogramas | 0 | 13.7 | sin audio en esos segundos |
| Monaco Grand Prix (U) [!].z64 | NMGE.apk | 99.92 % | imagen 2D | 15 | 15.4 |  |
| Monopoly (U) [!].z64 | NMOE.apk | 100.00 % | dibuja, pantalla negra | 0 | 4.8 |  |
| Monster Truck Madness 64 (U) (!).n64 | NM3E.apk | 100.00 % | abierta sin fotogramas | 0 | 9.7 | sin audio en esos segundos |
| Mortal Kombat 4 (U) [!].z64 | NM4E.apk | 100.00 % | abierta sin fotogramas | 0 | 16.0 | sin audio en esos segundos |
| Mortal Kombat Trilogy (U) (V1.2) [!].z64 | NMKE.apk | 99.62 % | dibuja, pantalla negra | 0 | 13.1 | sin audio en esos segundos |
| MRC - Multi Racing Championship (U) [!].z64 | NMRE.apk | 99.81 % | abierta sin fotogramas | 0 | 11.6 |  |
| Ms. Pac-Man Maze Madness (U) [!].z64 | NP9E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.9 |  |
| Mystical Ninja - Starring Goemon (U) [!].z64 | NG5E.apk | 99.46 % | abierta sin fotogramas | 0 | 15.2 | sin audio en esos segundos |
| N64 1080 Snowboarding (JU).z64 | NTEA.apk | 99.79 % | abierta sin fotogramas | 0 | 12.8 | sin audio en esos segundos / sin gancho osViSetEvent |
| Nagano Olympic Hockey _98 (U) [!].z64 | NHNE.apk | 100.00 % | imagen 2D | 28 | 8.8 |  |
| Nagano Winter Olympics _98 (U) [!].z64 | NH5E.apk | 99.86 % | 3D | 57 | 13.1 |  |
| Namco Museum 64 (U) [!].z64 | NNME.apk | 100.00 % | imagen corrupta (ruido) | 0 | 5.8 |  |
| NASCAR 2000 (U) [!].z64 | NN2E.apk | 100.00 % | 3D | 14 | 12.3 |  |
| NASCAR 99 (U) [!].z64 | N9CE.apk | 100.00 % | 3D | 14 | 12.7 | sin audio en esos segundos |
| NBA Courtside 2 - Featuring Kobe Bryant (U) [!].z64 | NCKE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 17.1 | sin audio en esos segundos |
| NBA Hangtime (U) [!].z64 | NXGE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.6 | sin audio en esos segundos |
| NBA In the Zone 2000 (U) [!].z64 | NWZE.apk | 100.00 % | abierta sin fotogramas | 0 | 17.3 |  |
| NBA In the Zone _98 (U) [!].z64 | NBAE.apk | 99.92 % | 3D | 57 | 13.5 |  |
| NBA In the Zone _99 (U) [!].z64 | NB2E.apk | 100.00 % | imagen 2D | 58 | 13.9 |  |
| NBA Jam 99 (U) [!].z64 | NB9E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.4 |  |
| NBA Live 2000 (U) [!].z64 | NNLE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.7 | sin audio en esos segundos |
| NBA Live 99 (U) [!].z64 | N9BE.apk | 100.00 % | dibuja, pantalla negra | 0 | 16.0 | sin audio en esos segundos |
| NBA Showtime - NBA on NBC (U) [!].z64 | NSOE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 17.1 | sin audio en esos segundos |
| New Tetris, The (U) [!].z64 | NRIE.apk | 100.00 % | abierta sin fotogramas | 0 | 12.2 | sin audio en esos segundos |
| NFL Blitz (U) [!].z64 | NBZE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 15.6 |  |
| NFL Blitz - Special Edition (U) [!].z64 | NSZE.apk | 99.96 % | abierta sin fotogramas | 0 | 17.2 | sin audio en esos segundos / sin gancho osViSetEvent |
| NFL Blitz 2000 (U) [!].z64 | NBIE.apk | 100.00 % | imagen 2D | 0 | 16.6 | sin audio en esos segundos |
| NFL Blitz 2001 (U) [!].z64 | NFBE.apk | 99.96 % | abierta sin fotogramas | 0 | 17.1 | sin audio en esos segundos / sin gancho osViSetEvent |
| NFL Quarterback Club 2000 (U) [!].z64 | NQBE.apk | 100.00 % | imagen 2D | 0 | 13.1 | sin audio en esos segundos / sin gancho osViSetEvent |
| NFL Quarterback Club 2001 (U) [!].z64 | NQCE.apk | 100.00 % | imagen 2D | 0 | 13.3 | sin audio en esos segundos |
| NFL Quarterback Club 98 (U) [!].z64 | NQ8E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 9.8 |  |
| NFL Quarterback Club 99 (U) [!].z64 | NQ9E.apk | 100.00 % | imagen 2D | 0 | 13.1 | sin audio en esos segundos / sin gancho osViSetEvent |
| NHL 99 (U) [!].z64 | N9HE.apk | 100.00 % | dibuja, pantalla negra | 0 | 13.5 | sin audio en esos segundos |
| NHL Blades of Steel _99 (U) [!].z64 | NHOE.apk | 100.00 % | 3D | 58 | 13.9 |  |
| NHL Breakaway 98 (U) [!].z64 | NHLE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 14.3 | sin audio en esos segundos |
| NHL Breakaway 99 (U) [!].z64 | NH9E.apk | 99.96 % | imagen corrupta (ruido) | 0 | 12.6 | sin audio en esos segundos |
| Nightmare Creatures (U) [!].z64 | NNCE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 14.0 |  |
| Nuclear Strike 64 (U) [!].z64 | NCEE.apk | 100.00 % | abierta sin fotogramas | 0 | 20.7 |  |
| Off Road Challenge (U) [!].z64 | NOFE.apk | 100.00 % | dibuja, pantalla negra | 41 | 10.3 |  |
| Ogre Battle 64 - Person of Lordly Caliber (U) [!].z64 | NOBE.apk | 99.97 % | abierta sin fotogramas | 0 | 41.7 | sin audio en esos segundos |
| Olympic Hockey Nagano _98 (U) [!].v64 | NHNE_2.apk | 100.00 % | imagen 2D | 28 | 8.8 |  |
| Paper Mario (U) [!].z64 | NMQE.apk | 99.92 % | abierta sin fotogramas | 0 | 29.7 | sin audio en esos segundos |
| Paperboy (U) [!].z64 | NYPE.apk | 93.23 % | imagen corrupta (ruido) | 0 | 9.2 | sin audio en esos segundos |
| Penny Racers (U) [!].z64 | NCRE.apk | 99.85 % | imagen 2D | 7 | 5.0 |  |
| Perfect Dark (U) (V1.1) [!].z64 | NPDE.apk | 100.00 % | abierta sin fotogramas | 0 | 36.7 | sin audio en esos segundos |
| PGA European Tour (U) [!].z64 | NEAE.apk | 100.00 % | abierta sin fotogramas | 0 | 16.3 | sin audio en esos segundos |
| Pilotwings 64 (U) [!].z64 | NPWE.apk | 100.00 % | 3D | 37 | 8.3 |  |
| Pokemon Puzzle League (U) [!].z64 | NPNE.apk | 100.00 % | abierta sin fotogramas | 0 | 24.8 | sin audio en esos segundos / sin gancho osViSetEvent |
| Pokemon Snap (U) [!].z64 | NPFE.apk | 100.00 % | 3D | 16 | 12.3 |  |
| Pokemon Stadium (U) [!].z64 | NPOE.apk | 96.24 % | 3D | 21 | 30.4 | sin audio en esos segundos |
| Pokemon Stadium 2 (U) [!].z64 | NP3E.apk | 87.81 % | 3D | 3 | 52.6 |  |
| Polaris Sno Cross (U) [!].z64 | NPXE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 10.9 | sin audio en esos segundos |
| Power Rangers - Lightspeed Rescue (U) [!].z64 | NPUE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 11.6 |  |
| Powerpuff Girls, The - Chemical X-traction (U) [!].z64 | NPQE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 6.2 |  |
| Quake 2 (U) (!).n64 | NQ2E_2.apk | 100.00 % | abierta sin fotogramas | 0 | 13.3 | sin audio en esos segundos |
| Quake 64 (U) [!].z64 | NQKE.apk | 100.00 % | imagen 2D | 1 | 13.4 |  |
| Quake II (U) [!].z64 | NQ2E.apk | 100.00 % | abierta sin fotogramas | 0 | 13.3 | sin audio en esos segundos |
| Quest 64 (U) [!].z64 | NETE.apk | 100.00 % | dibuja, pantalla negra | 58 | 9.2 |  |
| Rally Challenge 2000 (U) [!].z64 | NWQE.apk | 100.00 % | abierta sin fotogramas | 0 | 11.7 |  |
| Rampage - World Tour (U) (!).n64 | NRPE.apk | 100.00 % | imagen 2D | 60 | 13.0 | sin audio en esos segundos |
| Rampage 2 - Universal Tour (U) [!].z64 | N2PE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 13.1 | sin audio en esos segundos |
| Rat Attack (U) [!].z64 | NRTE.apk | 99.89 % | imagen corrupta (ruido) | 0 | 6.9 |  |
| Rayman 2 - The Great Escape (U) (!).n64 | NY2E.apk | 100.00 % | imagen 2D | 0 | 21.7 |  |
| Razor Freestyle Scooter (U) [!].z64 | NFQE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 8.6 | sin audio en esos segundos |
| Re-Volt (U) (!).n64 | NRVE.apk | 65.93 % | abierta sin fotogramas | 0 | 11.3 | sin audio en esos segundos |
| Ready 2 Rumble Boxing (U) [!].z64 | NRDE.apk | 100.00 % | 3D | 58 | 31.2 |  |
| Ready 2 Rumble Boxing Round 2 (U) [!].z64 | N22E.apk | 100.00 % | 3D | 29 | 30.2 |  |
| Resident Evil 2 (U) [!].z64 | NREE.apk | 99.91 % | dibuja, pantalla negra | 72 | 65.1 |  |
| Road Rash 64 (U) [!].z64 | NROE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 21.6 |  |
| Roadsters (U) [!].z64 | NRRE.apk | 99.68 % | imagen 2D | 4 | 11.1 |  |
| Robotron 64 (U) [!].z64 | NRXE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 4.9 |  |
| Rocket - Robot on Wheels (U) [!].z64 | NSUE.apk | 100.00 % | imagen 2D | 29 | 10.5 |  |
| RR64 - Ridge Racer 64 (U) [!].z64 | NRZE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 21.0 |  |
| Rugrats - Scavenger Hunt (U) [!].z64 | NRGE.apk | 99.86 % | dibuja, pantalla negra | 20 | 14.5 |  |
| Rugrats in Paris - The Movie (U) [!].z64 | NRKE.apk | 99.90 % | dibuja, pantalla negra | 0 | 13.6 |  |
| Rush 2 - Extreme Racing USA (U) [!].z64 | NR2E.apk | 99.74 % | imagen corrupta (ruido) | 0 | 12.1 | sin audio en esos segundos |
| S.C.A.R.S. (U) [!].z64 | NCSE.apk | 100.00 % | abierta sin fotogramas | 0 | 6.1 | sin audio en esos segundos |
| San Francisco Rush 2049 (U) [!].z64 | NRUE.apk | 98.97 % | imagen corrupta (ruido) | 0 | 12.4 | sin audio en esos segundos |
| Scooby-Doo - Classic Creep Capers (U) [!].z64 | NSYE.apk | 100.00 % | abierta sin fotogramas | 0 | 11.9 |  |
| Shadow Man (U) [!].z64 | NSDE.apk | 96.63 % | abierta sin fotogramas | 0 | 30.6 | sin audio en esos segundos |
| Shadowgate 64 - Trials of the Four Towers (U) [!].z64 | NSGE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.0 | sin audio en esos segundos |
| Sim City 2000 (J) [!].v64 | NS2J.apk | 100.00 % | dibuja, pantalla negra | 28 | 7.7 |  |
| Snowboard Kids (U) [!].z64 | NSKE.apk | 100.00 % | imagen 2D | 0 | 8.0 | sin audio en esos segundos |
| Snowboard Kids 2 (U) [!].z64 | NK2E.apk | 100.00 % | dibuja, pantalla negra | 60 | 13.5 |  |
| South Park (U) [!].z64 | NDTE.apk | 62.18 % | abierta sin fotogramas | 0 | 15.1 | sin audio en esos segundos |
| South Park - Chef_s Luv Shack (U) (!).n64 | NCYE.apk | 100.00 % | abierta sin fotogramas | 0 | 15.2 | sin audio en esos segundos |
| South Park Rally (U) [!].z64 | NPRE.apk | 100.00 % | abierta sin fotogramas | 0 | 16.1 | sin audio en esos segundos |
| Space Invaders (U) (!).n64 | NIVE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 8.1 |  |
| Spacestation Silicon Valley (U) [!].z64 | NSVE.apk | 99.88 % | abierta sin fotogramas | 0 | 10.8 |  |
| Spider-Man (U) [!].z64 | NSLE.apk | 100.00 % | imagen 2D | 0 | 30.7 | sin audio en esos segundos |
| Star Fox 64 (U) [!].z64 | NFXE.apk | 100.00 % | imagen 2D | 30 | 16.9 |  |
| Star Soldier Vanishing Earth (U) [!].z64 | NS6E.apk | 100.00 % | imagen 2D | 29 | 11.1 |  |
| Star Wars - Episode 1 - Racer (U) (!).n64 | NEPE_2.apk | 100.00 % | abierta sin fotogramas | 0 | 27.7 | sin audio en esos segundos |
| Star Wars - Rogue Squadron (U) (!).n64 | NRSE.apk | 99.84 % | abierta sin fotogramas | 0 | 17.6 | sin audio en esos segundos |
| Star Wars - Shadows of the Empire (U) (V1.2) [!].z64 | NSWE.apk | 100.00 % | dibuja, pantalla negra | 33 | 14.6 |  |
| Star Wars Episode I - Battle for Naboo (U) [!].z64 | NNAE.apk | 83.70 % | abierta sin fotogramas | 0 | 28.2 | sin audio en esos segundos |
| Star Wars Episode I - Racer (U) [!].z64 | NEPE.apk | 100.00 % | abierta sin fotogramas | 0 | 27.7 | sin audio en esos segundos |
| StarCraft 64 (U) [!].z64 | NSQE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 30.0 | sin audio en esos segundos |
| Starshot - Space Circus Fever (U) [!].z64 | NSCE.apk | 99.77 % | abierta sin fotogramas | 0 | 13.0 | sin audio en esos segundos |
| Super Bowling 64 (U) [!].z64 | NBWE.apk | 100.00 % | abierta sin fotogramas | 0 | 6.9 |  |
| Super Mario 64 (USA).z64 | NSME.apk | 100.00 % | 3D | 15 | 9.9 |  |
| Super Smash Bros. (U) [!].z64 | NALE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 17.6 |  |
| Supercross 2000 (U) [!].z64 | NSXE.apk | 100.00 % | dibuja, pantalla negra | 0 | 16.7 | sin audio en esos segundos |
| Superman (U) (M3) [!].z64 | NSPE.apk | 100.00 % | dibuja, pantalla negra | 56 | 8.2 |  |
| Tetrisphere (U) [!].z64 | NTPE.apk | 100.00 % | 3D | 53 | 9.2 |  |
| The Legend of Zelda Ocarina of Time Master Quest.v64 | NZLE.apk | 100.00 % | abierta sin fotogramas | 0 | 37.4 | sin audio en esos segundos / sin gancho osViSetEvent |
| The New Tetris (U) (!).n64 | NRIE_2.apk | 100.00 % | abierta sin fotogramas | 0 | 12.2 | sin audio en esos segundos |
| Tigger_s Honey Hunt (U) [!].z64 | NT9E.apk | 100.00 % | dibuja, pantalla negra | 0 | 14.6 | sin audio en esos segundos |
| Tom and Jerry in Fists of Furry (U) [!].z64 | NTJE.apk | 100.00 % | imagen 2D | 0 | 10.4 |  |
| Tom Clancy_s Rainbow Six (U) [!].z64 | NR6E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 15.8 |  |
| Tonic Trouble (U) (V1.1) [!].z64 | NTTE.apk | 100.00 % | imagen 2D | 0 | 13.9 | sin audio en esos segundos |
| Tony Hawk_s Pro Skater 2 (U) [!].z64 | NTQE.apk | 100.00 % | abierta sin fotogramas | 0 | 17.6 | sin audio en esos segundos |
| Tony Hawk_s Pro Skater 3 (U).z64 | N3TE.apk | 100.00 % | imagen 2D | 0 | 17.4 | sin audio en esos segundos |
| Top Gear Hyper-Bike (U) (!).n64 | NGBE.apk | 99.91 % | dibuja, pantalla negra | 25 | 17.2 | sin audio en esos segundos |
| Top Gear Overdrive (U) [!].z64 | NRCE.apk | 100.00 % | imagen 2D | 58 | 13.3 | sin audio en esos segundos |
| Top Gear Rally (U) [!].z64 | NGRE.apk | 100.00 % | imagen 2D | 30 | 7.6 | sin audio en esos segundos |
| Top Gear Rally 2 (U) [!].z64 | NL2E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.7 |  |
| Toy Story 2 (U) [!].z64 | NTHE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.4 | sin audio en esos segundos |
| Transformers - Beast Wars Transmetal (U) [!].v64 | NOHE.apk | 100.00 % | imagen 2D | 29 | 12.2 |  |
| Triple Play 2000 (U) [!].z64 | N3PE.apk | 100.00 % | imagen 2D | 11 | 16.9 | sin audio en esos segundos |
| Turok - Dinosaur Hunter (U) (V1.2) [!].z64 | NTUE.apk | 100.00 % | 3D | 3 | 10.1 |  |
| Turok 2 - Seeds of Evil (U) (!).n64 | NT2E.apk | 70.81 % | abierta sin fotogramas | 0 | 30.4 | sin audio en esos segundos |
| Turok 3 - Shadow of Oblivion (U) [!].n64 | NTKE.apk | 64.58 % | abierta sin fotogramas | 0 | 28.6 | sin audio en esos segundos |
| Twisted Edge Extreme Snowboarding (U) [!].z64 | NSBE.apk | 100.00 % | 3D | 27 | 12.6 |  |
| V-Rally Edition 99 (U) (!).n64 | NVLE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 9.7 | sin audio en esos segundos |
| Vigilante 8 (U) (!).n64 | NV8E.apk | 100.00 % | abierta sin fotogramas | 0 | 9.1 | sin audio en esos segundos |
| Vigilante 8 - 2nd Offense (U) [!].v64 | NVGE.apk | 100.00 % | abierta sin fotogramas | 0 | 12.8 | sin audio en esos segundos |
| Virtual Pool 64 (U) [!].z64 | NVRE.apk | 100.00 % | imagen 2D | 60 | 7.5 | sin audio en esos segundos |
| Waialae Country Club-True Golf Classics (U) [!].z64 | NWLE.apk | 100.00 % | abierta sin fotogramas | 0 | 16.7 | sin audio en esos segundos |
| War Gods (U) [!].z64 | NWAE.apk | 100.00 % | dibuja, pantalla negra | 1 | 13.4 | sin audio en esos segundos |
| Wave Race 64 (U) (V1.1) (!).n64 | NWRE.apk | 99.47 % | imagen 2D | 0 | 9.1 | sin audio en esos segundos |
| Wayne Gretzky_s 3D Hockey _98 (U) [!].z64 | NW8E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 9.3 | sin audio en esos segundos |
| WCW Backstage Assault (U) [!].z64 | NWVE.apk | 87.60 % | abierta sin fotogramas | 0 | 27.3 | sin audio en esos segundos |
| WCW Mayhem (U) [!].z64 | NWME.apk | 88.97 % | dibuja, pantalla negra | 0 | 14.2 | sin audio en esos segundos |
| WCW vs. nWo - World Tour (U) (V1.1) [!].z64 | NWNE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 10.8 |  |
| WCW-nWo Revenge (U) [!].z64 | NW2E.apk | 100.00 % | abierta sin fotogramas | 0 | 14.5 | sin audio en esos segundos |
| Wetrix (U) [!].z64 | NWTE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 7.0 |  |
| Wheel of Fortune (U) [!].z64 | NWFE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 4.1 | sin audio en esos segundos |
| WinBack - Covert Operations (U) (!).n64 | NWDE.apk | 100.00 % | abierta sin fotogramas | 0 | 14.0 |  |
| Wipeout 64 (U) [!].z64 | NWPE.apk | 99.71 % | abierta sin fotogramas | 0 | 7.9 | sin audio en esos segundos / sin gancho osViSetEvent |
| World Cup 98 (U) [!].z64 | N8WE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 14.3 | sin audio en esos segundos |
| World Driver Championship (U) [!].z64 | NWOE.apk | 100.00 % | imagen corrupta (ruido) | - | 16.2 |  |
| World is Not Enough, The (U) [!].z64 | NO7E.apk | 99.16 % | abierta sin fotogramas | 0 | 28.8 | sin audio en esos segundos |
| Worms - Armageddon (U) (!).n64 | NADE.apk | 100.00 % | dibuja, pantalla negra | 0 | 12.6 |  |
| WWF - War Zone (U) [!].z64 | NWWE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 13.8 | sin audio en esos segundos |
| WWF Attitude (U) [!].z64 | NTIE.apk | 99.97 % | imagen corrupta (ruido) | 0 | 32.7 | sin audio en esos segundos |
| WWF No Mercy (U) [!].z64 | NW4E.apk | 100.00 % | imagen corrupta (ruido) | 0 | 29.8 | sin audio en esos segundos |
| WWF WrestleMania 2000 (U) (!).n64 | NWXE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 25.5 |  |
| Xena Warrior Princess - Talisman of Fate (U) [!].z64 | NXFE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 12.5 | sin audio en esos segundos |
| Yoshi_s Story (U) [!].z64 | NYSE.apk | 100.00 % | imagen corrupta (ruido) | 0 | 15.2 |  |
