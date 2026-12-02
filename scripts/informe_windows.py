"""Genera compatibilidad_windows.md a partir de build/Release/lote_windows.jsonl (scripts/probar_windows.py).

Las medidas (fotogramas por segundo, audio, cobertura, firma del atasco) salen del resultado de cada prueba; el
VEREDICTO de cada juego es lo que se ve en sus capturas (build/Release/lote_windows/<ID>-{a,b,c}.jpg), anotado a mano
aqui porque "hay imagen" no basta: un framebuffer de ruido o una barra de arranque tambien tienen contraste.

    python scripts/informe_windows.py
"""
import json
import os
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.path.join(ROOT, "build", "Release", "lote_windows.jsonl")
OUT = os.path.join(ROOT, "compatibilidad_windows.md")

# id: (veredicto, nota)
VEREDICTO = {
    "NERE": ("2D / interfaz", "mapa de Tokio con retrato (menu del juego), 59 fps"),
    "NAGE": ("2D / interfaz", "seleccion de maquina; la linea de audio anota 30 M de muestras descartadas (anillo lleno)"),
    "NAME": ("negra", "con el arranque corregido crea 10 hilos y ya no se cuelga; espera al SI (mando) sin dibujar"),
    "N32E": ("2D / interfaz", "menu principal completo a 59 fps; era la ROM que mas ganaba con el arreglo de bootproc"),
    "NLCE": ("2D / interfaz", "logotipo y aviso de Controller Pak; ~4 fps"),
    "NBKE": ("3D", "logotipo de Nintendo 64 animado y escena de la introduccion; cielo y fondos en negro, audio n_audio estable"),
    "NB7E": ("3D", "primer plano de la introduccion (rio y pared), no avanza; audio n_audio estable a 20 fps"),
    "NBXE": ("2D / interfaz", "menu de Controller Pak a 30 fps"),
    "NBQE": ("3D", "historia con tanques a 27 fps; audio con 20 % de silencio"),
    "NMUE": ("2D / interfaz", "logotipo y menu a 30 fps, audio estable"),
    "NBFE": ("parcial", "ahora a 30 fps con audio; el texto sale corrupto (verde) y luego negro"),
    "NBCE": ("3D", "pantalla de camiones con modelo 3D; 0 fps medidos porque la escena esta casi quieta"),
    "NBLE": ("2D / interfaz", "menu con ilustracion a 50 fps, audio estable"),
    "NBUE": ("parcial", "dibuja 1153 listas a 50 fps; la captura final cae en un fundido negro (antes salio una pantalla blanca)"),
    "NBYE": ("negra", "imagen de lineas oscuras; un descompresor recorre ~1300 M de direcciones fuera de memoria"),
    "NAYE": ("negra", "tras detectar su osPiStartDma ya no descomprime ceros, abre el audio y lanza una tarea del RSP, pero un hilo salta a una direccion invalida (0x03400008) y no llega a dibujar"),
    "NARE": ("no arranca", "0 hilos: su bootproc (0x80000488) no llega a crear ninguno"),
    "NACE": ("atascado en carga", "barra de arranque; accesos fuera de memoria en bucle como Aidyn"),
    "NAHE": ("negra", "7 hilos, 294 DMA; ultimo acceso al AI y al SI"),
    "NB4E": ("ruido", "framebuffer sin inicializar; ultimo acceso al SI"),
    "NJQE": ("negra", "10 hilos; espera la tarea del RSP"),
    "NZOE": ("negra", "11 hilos y 14 llamadas al interprete; ultimo acceso al SI"),
    "NNSE": ("negra", "1400 DMA de cartucho y casi nada de E/S; lee la ROM del PIF (0x1FC007FC)"),
    "NBPE": ("negra", "13 hilos; una sola lista grafica; ultimo acceso al SI"),
    "NBHE": ("atascado en carga", "barra de arranque; ultimo acceso al SI"),
    "NBME": ("atascado en carga", "barra de arranque; 3 hilos, lee la ROM del PIF"),
    "NBVE": ("negra", "8 hilos; ultimo acceso a la interrupcion del MI"),
    "NBDE": ("ruido", "framebuffer sin inicializar; sondea VI_CURRENT"),
    "NBOE": ("no arranca", "0 hilos: su arranque (`jr`) no llega a crear ninguno"),
    "NOWE": ("ruido", "framebuffer sin inicializar; escribe hasta 0x11FFFFE0"),
    "NB3E": ("ruido", "framebuffer sin inicializar; ~320 M de accesos fuera de memoria"),
}
FUNCIONA = ("2D / interfaz", "3D")


def main():
    last = {}
    with open(RESULTS, encoding="utf-8") as f:
        for line in f:
            r = json.loads(line)
            last[r["rom"]] = r
    rows = sorted(last.values(), key=lambda r: r["rom"].lower())
    counts = {}
    table = []
    for r in rows:
        verdict, note = VEREDICTO.get(r["id"], ("sin revisar", ""))
        counts[verdict] = counts.get(verdict, 0) + 1
        audio = r.get("audio") or {}
        table.append("| %s | %s | %s | %s | %s | %s | %s |" % (
            r["rom"], r["id"],
            ("%.2f %%" % (100.0 * (r.get("total", 0) - r.get("sin_cubrir", 0)) / r["total"])) if r.get("total") else "-",
            verdict,
            ("%.0f" % r["fps_juego"]) if r.get("fps_juego") else "-",
            ("%d" % audio["entrada"]) if audio.get("entrada") else "sin audio",
            note))
    working = sum(counts.get(v, 0) for v in FUNCIONA)
    partial = counts.get("parcial", 0)
    out = ["# Compatibilidad en Windows (.exe), bloque A-B", "",
           "Generado por `scripts/informe_windows.py` el %s a partir de `scripts/probar_windows.py`." % time.strftime("%Y-%m-%d %H:%M"), "",
           "**Que se comprueba:** cada ROM se recompila a C, se exporta a un proyecto de CMake y se compila con MSVC (Release). El `.exe` se",
           "ejecuta 22 s en un Windows 11 con una RX 6600 (OpenGL 3.3 nucleo y WASAPI): a los 7 s se captura la ventana, se pulsa Start y A",
           "dos veces y se capturan otros dos fotogramas. Despues se borran el proyecto y el `.exe`. No prueba que se pueda jugar.", "",
           "- ROMs del bloque (inicial A o B): %d. Compilan y arrancan sin cerrarse: %d." % (len(rows), sum(1 for r in rows if r.get("ok") and r.get("vivo"))),
           "- **Con imagen del juego** (2D / interfaz o 3D): %d de %d (%.0f %%); con dibujo parcial: %d. El objetivo de la mitad (16) **no se alcanzo**." % (
               working, len(rows), 100.0 * working / len(rows), partial), "",
           "| Veredicto | Juegos |", "|---|---|"]
    for key in ("3D", "2D / interfaz", "parcial", "negra", "ruido", "atascado en carga", "no arranca", "sin revisar"):
        if counts.get(key):
            out.append("| %s | %d |" % (key, counts[key]))
    out += ["", "- **3D / 2D / interfaz**: la captura muestra el juego (geometria, menus, textos).",
            "- **parcial**: dibuja listas graficas pero la imagen es incorrecta o desaparece.",
            "- **negra**: la ventana se queda en negro; el juego arranca hilos pero nunca llega a mostrar nada.",
            "- **ruido**: se ve el framebuffer sin inicializar (memoria basura): el juego aun no ha dibujado.",
            "- **atascado en carga**: se ve la barra de arranque del puerto (el juego no ha enviado ninguna lista grafica).",
            "- **no arranca**: 0 hilos creados.", "",
            "| Juego | ID | Cobertura | Veredicto | FPS | Audio (muestras/s) | Nota |", "|---|---|---|---|---|---|---|"]
    out += table
    out += ["", "## Ronda 2 (2-dic-2026)", "",
            "- **osPiStartDma con marco de pila pequeno** (Aidyn Chronicles y otros): no coincidia con la firma de marco -0x28 y el motor no la enganchaba; la lectura",
            "  del cartucho pasaba por el gestor de PI de la propia libultra y el descompresor arrancaba antes de la DMA. `isCompactPiStartDma` (exportador) la reconoce",
            "  por la forma de su codigo: Aidyn ya no descomprime ceros. A Bug's Life, Army Men: Air Combat y Bust-A-Move 99 **no** eran esta causa: siguen en bucles",
            "  de cientos de millones de accesos (Air Combat limpia un framebuffer cuya direccion sale basura: tabla de punteros 0x800B7934).",
            "- **`G_SETBLENDCOLOR` no es la causa del cielo negro de Banjo-Kazooie**: el juego fija siempre (0,0,0) con alfa 0x80, el umbral del alfa. Se guarda el valor",
            "  (`g_blendColor`) pero no cambia el dibujo. La causa de los fondos sigue sin identificar.",
            "- **Espera del SI**: no se arreglo; Bassmasters no tiene ninguna `osSetEventMesg` reconocible y Army Men 1 registra sus eventos pero el hilo grafico espera una tarea del RSP que nunca llega.",
            "- Nota de captura: durante estas pruebas la **Lupa de Windows** (zoom 200 %) estaba activa en el equipo y ampliaba las capturas; las medidas (fps, audio) no se ven afectadas.",
            "",
            "## Causas encontradas en la ronda 1", "",
            "- **Arranque con memset delante (arreglado)**: Army Men: Sarge's Heroes 2 (y 1) llaman tres veces a una funcion `memset` antes de su",
            "  bootproc; el detector tomaba la primera llamada y ejecutaba el relleno con argumentos a cero, que recorria 4 GiB. Ahora se saltan las",
            "  funciones cortas sin llamadas que acaban en `jr`: Sarge's Heroes 2 pasa a mostrar su menu completo a 59 fps.",
            "- **Descompresores que leen ceros** (Aidyn Chronicles, A Bug's Life, Army Men: Air Combat, Bust-A-Move 99): la funcion de la biblioteca",
            "  del juego que trae los datos del cartucho no los deja en la RDRAM y el descompresor corre sin fin (centenares de millones de accesos",
            "  fuera de memoria). La linea `ACCESO FUERA DE MEMORIA` del registro de Windows da las ultimas funciones recompiladas.",
            "- **Espera del SI** (Army Men 1, Asteroids, Bassmasters, Battlezone, Blues Brothers, Body Harvest): ultimo acceso a los registros del",
            "  mando y nada despues; los hilos esperan colas sin evento registrado (la linea `STATUS2` lo lista).",
            "- **Banjo-Kazooie**: logotipo animado y escena de la introduccion con audio `n_audio` estable, pero cielo y fondos en negro.",
            "  **Banjo-Tooie**: sigue en el primer plano de la introduccion; en Windows se ve igual que en Android (el fallo es del motor, no de la tarjeta).",
            ""]
    with open(OUT, "w", encoding="utf-8") as f:
        f.write("\n".join(out))
    print("escrito", OUT, working, "de", len(rows))


if __name__ == "__main__":
    main()
