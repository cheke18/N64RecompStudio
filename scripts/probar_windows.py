"""Compila el catalogo de ROMs a .exe de Windows y comprueba que arrancan, sin acumular disco.

Por cada ROM: N64RecompCli --destino windows --exe (analisis, C, proyecto CMake y compilacion con MSVC) -> se borra
el proyecto -> se ejecuta el .exe unos segundos (scripts/probar_exe.ps1: ventana, imagen, Start / A, vivo o no) ->
se borra el .exe. Solo quedan las capturas reducidas (build/Release/lote_windows/) y el resumen
build/Release/lote_windows.jsonl. Es reanudable: lo ya probado no se repite.

    python scripts/probar_windows.py --desde A --hasta B       # por inicial del nombre del archivo
    python scripts/probar_windows.py --solo "Banjo" --rehacer
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import queue

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compilar_catalogo as android  # noqa: E402  (catalogo e identificadores de ROM)

ROOT = android.ROOT
RELEASE = android.RELEASE
CLI = android.CLI
TEMPLATE = android.TEMPLATE
WORK = os.path.join(RELEASE, "win_projects", "_lote")
OUT = os.path.join(RELEASE, "win_out", "_lote")
SHOTS = os.path.join(RELEASE, "lote_windows")
RESULTS = os.path.join(RELEASE, "lote_windows.jsonl")
PROBE = os.path.join(ROOT, "scripts", "probar_exe.ps1")


def remove(path):
    """Borra una carpeta de trabajo; solo dentro de win_projects/_lote o win_out/_lote."""
    absolute = os.path.abspath(path)
    if not (absolute.startswith(os.path.abspath(WORK)) or absolute.startswith(os.path.abspath(OUT))):
        raise RuntimeError("carpeta fuera del area de trabajo: " + path)

    def writable(function, target, _):
        os.chmod(target, 0o700)
        function(target)

    for _ in range(6):
        if not os.path.exists(path):
            return
        try:
            shutil.rmtree("\\\\?\\" + absolute, onerror=writable)
        except OSError:
            time.sleep(2)


def read_results():
    done = {}
    if os.path.exists(RESULTS):
        with open(RESULTS, encoding="utf-8") as f:
            for line in f:
                try:
                    r = json.loads(line)
                    done[r["rom"]] = r
                except (ValueError, KeyError):
                    pass
    return done


def save_result(r):
    with open(RESULTS, "a", encoding="utf-8") as f:
        f.write(json.dumps(r, ensure_ascii=False) + "\n")


def run(command, timeout, cwd=ROOT):
    p = subprocess.Popen(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        out, _ = p.communicate(timeout=timeout)
        return p.returncode, out.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(p.pid)], capture_output=True)
        out, _ = p.communicate()
        return -999, out.decode("utf-8", "replace") + "\nTIEMPO AGOTADO (%d s)" % timeout

def build(rom, gid, name):
    """Deja win_out/_lote/<name>/<ID>.exe y borra el proyecto. Devuelve (resultado parcial, ruta del exe o None)."""
    r = {"rom": os.path.basename(rom), "id": gid, "ok": False}
    base = os.path.join(WORK, "b")
    remove(base)
    os.makedirs(base)
    out = os.path.join(OUT, name)
    remove(out)
    started = time.time()
    try:
        code, text = run([CLI, "--rom", rom, "--plantilla", TEMPLATE, "--recomp", os.path.join(base, "rec"),
                          "--proyecto", os.path.join(base, "prj"), "--destino", "windows", "--exe", out], ARGS.limite)
        result = re.search(r"^RESULTADO (.*)$", text, re.M)
        fields = dict(re.findall(r"(\w+)=(\S+)", result.group(1))) if result else {}
        title = re.search(r"^JUEGO .*titulo=(.*)$", text, re.M)
        r["titulo"] = title.group(1).strip() if title else ""
        for key in ("funciones", "compiladas", "total", "sin_cubrir"):
            if key in fields:
                r[key] = int(fields[key])
        r["compilacion_s"] = round(time.time() - started)
        exe = os.path.join(out, gid + ".exe")
        if code != 0 or fields.get("ok") != "1" or not os.path.exists(exe):
            r["etapa"] = fields.get("etapa", "cli")
            errors = [l.strip()[:260] for l in text.splitlines() if re.search(r"error|ERROR|TIEMPO", l)][:5]
            r["error"] = errors or [l[:260] for l in text.splitlines()[-4:]]
            return r, None
        r["ok"] = True
        r["exe_mb"] = round(os.path.getsize(exe) / 1048576, 1)
        return r, exe
    finally:
        remove(base)  # proyecto y recompilacion: lo que mas pesa


def log_summary(folder):
    path = os.path.join(folder, "n64port.log")
    info = {}
    if not os.path.exists(path):
        return info
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    fps = [l for l in lines if l.startswith("PERF juego=")]
    audio = [l for l in lines if l.startswith("PERF audio:")]
    if fps:
        m = re.search(r"juego=([\d.]+) fps pantalla=([\d.]+)", fps[-1])
        if m:
            info["fps_juego"], info["fps_pantalla"] = float(m.group(1)), float(m.group(2))
    if audio:
        rows = []
        for l in audio[-3:]:
            m = re.search(r"entrada (\d+) muestras/s, salida (\d+)/s, silencio (\d+), descartadas (\d+)", l)
            if m:
                rows.append([int(g) for g in m.groups()])
        if rows:
            info["audio"] = {"entrada": max(r[0] for r in rows), "salida": max(r[1] for r in rows),
                             "silencio": sum(r[2] for r in rows), "descartadas": sum(r[3] for r in rows)}
    info["audio_abierto"] = any("AAudio: flujo abierto" in l for l in lines)
    info["glerror"] = sorted({m for l in lines for m in re.findall(r"glError=(0x[1-9A-Fa-f][0-9A-Fa-f]*)", l)})
    info["fps_lineas"] = len(fps)
    interesting = [l[:200] for l in lines if not l.startswith("PERF") and re.search(r"ERROR|Excepcion|sin manejador|no se pudo|fall(o|ó)", l)]
    info["avisos"] = interesting[:6]
    info["draws"] = max([int(m) for l in lines for m in re.findall(r"draws=(\d+)", l)] or [0])
    status = [l for l in lines if l.startswith("STATUS:")]
    if status:  # donde se quedo el juego: ultima funcion recompilada, ultimo registro de hardware leido / escrito
        m = re.search(r"cpuRun=(\d) fault=(\d) dma=(\d+) mmio=(\d+) sp=(\d+) draws=(\d+) lastFn=(0x\w+) lastR=(0x\w+) lastW=(0x\w+)", status[-1])
        if m:
            keys = ("cpu", "fallo", "dma", "mmio", "sp", "draws", "ultima_fn", "ultimo_r", "ultimo_w")
            info["firma"] = dict(zip(keys, m.groups()))
    status2 = [l for l in lines if l.startswith("STATUS2:")]
    if status2:  # eventos de libultra registrados (osSetEventMesg enganchado): 0 = ninguno
        m = re.search(r"SP=(0x\w+) SI=(0x\w+) AI=(0x\w+) VI=(0x\w+) PI=(0x\w+) DP=(0x\w+) nativos=(\d)", status2[-1])
        if m:
            info["eventos"] = {k: v != "0x00000000" for k, v in zip(("SP", "SI", "AI", "VI", "PI", "DP"), m.groups()[:6])}
            info["eventos"]["nativos"] = m.group(7) == "1"
    boot = [l for l in lines if l.startswith("BOOTPROC") or l.startswith("ROM ")]
    info["arranque"] = boot[:2]
    info["hilos"] = sum(1 for l in lines if l.startswith("osCreateThread"))
    info["interprete"] = sum(1 for l in lines if l.startswith("Interprete"))
    # primera linea de cada clase de alerta (agrupar por firma de atasco sin repetir la prueba)
    alerts = {}
    for l in lines:
        for kind in ("LOOKUP sin funcion", "Interprete:", "Planificador:", "ACCESO FUERA", "MMIO CALIENTE", "Excepcion", "ADVERTENCIA"):
            if l.startswith(kind) and kind not in alerts:
                alerts[kind] = re.sub(r"\s+", " ", l)[:200]
    if alerts:
        info["alertas"] = alerts
    dmas = [l for l in lines if l.startswith("osPiStartDma #")]
    info["pi_dma"] = len(dmas)
    info["repartidos"] = any(l.startswith("RCP: cuadros repartidos") for l in lines)  # modo de superficie conservada
    info["fuera_pantalla"] = any(l.startswith("RCP: imagen compuesta fuera de pantalla") for l in lines)
    return info


def gameplay_problems(folder, r):
    """Fallos durante una prueba larga, a partir de todas las lineas PERF (una cada 5 s) y de las capturas."""
    path = os.path.join(folder, "n64port.log")
    fps, audio = [], []
    if os.path.exists(path):
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.match(r"PERF juego=([\d.]+)", line)
                if m:
                    fps.append(float(m.group(1)))
                m = re.match(r"PERF audio:.*entrada (\d+) muestras/s.*silencio (\d+)", line)
                if m:
                    audio.append((int(m.group(1)), int(m.group(2))))
    problems = []
    if not r.get("vivo") or r.get("crash"):
        problems.append("se cierra")
    # Cuelgue: dos ventanas seguidas sin un solo cuadro despues de haber dibujado
    first = next((i for i, v in enumerate(fps) if v > 0), None)
    if first is None:
        problems.append("nunca dibuja")
    else:
        if any(a == 0 and b == 0 for a, b in zip(fps[first:], fps[first + 1:])):
            problems.append("se cuelga")
        moving = sorted(v for v in fps[first:] if v > 0)
        median = moving[len(moving) // 2]
        slow = sum(1 for v in moving if v < 0.6 * median)
        if slow >= 2:
            problems.append("caida de fps (%d de %d ventanas)" % (slow, len(moving)))
    sounding = next((i for i, (samples, _) in enumerate(audio) if samples > 0), None)
    if sounding is None:
        problems.append("sin audio")
    else:
        cuts = sum(1 for samples, silent in audio[sounding + 1:] if samples == 0 or silent > 0)
        if cuts:
            problems.append("cortes de audio (%d ventanas)" % cuts)
    dark = [b < 8 and c < 3 for b, c in zip(r.get("serie_brillo", []), r.get("serie_contraste", []))]
    if any(a and b for a, b in zip(dark, dark[1:])):
        problems.append("pantalla negra")
    return problems


def classify(r):
    if not r.get("ok"):
        return "no compila"
    if not r.get("vivo"):
        return "se cierra"
    bright = [b for b in r.get("brillo", []) if b is not None]
    contrast = [c for c in r.get("contraste", []) if c is not None]
    if not bright:
        return "sin ventana"
    if max(contrast or [0]) < 3 and max(bright) < 8:
        return "pantalla negra"
    if max(contrast or [0]) < 3:
        return "pantalla lisa"
    return "imagen"


def test(exe, name):
    folder = os.path.dirname(exe)
    seconds = ARGS.jugar or ARGS.segundos
    code, text = run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", PROBE, "-Exe", exe,
                      "-ShotDir", SHOTS, "-Name", name, "-Seconds", str(ARGS.segundos), "-Jugar", str(ARGS.jugar)],
                     seconds + 120)
    data = {}
    for line in reversed(text.splitlines()):
        if line.startswith("{"):
            try:
                data = json.loads(line)
            except ValueError:
                pass
            break
    data.pop("nombre", None)
    data.update(log_summary(folder))
    if ARGS.jugar:
        data["problemas"] = gameplay_problems(folder, data)
    return data


def main():
    global ARGS
    parser = argparse.ArgumentParser()
    parser.add_argument("--carpeta", default=os.path.join(ROOT, "roms"))
    parser.add_argument("--desde", default="A", help="inicial del nombre del archivo (incluida)")
    parser.add_argument("--hasta", default="B", help="inicial del nombre del archivo (incluida)")
    parser.add_argument("--solo", default="", help="solo las ROMs cuyo nombre contenga este texto")
    parser.add_argument("--segundos", type=int, default=22)
    # Zelda OoT, Command & Conquer o los de Ken Griffey tardan mas de 6 min en compilar: no son fallos
    parser.add_argument("--limite", type=int, default=1500, help="segundos como mucho para recompilar y compilar")
    parser.add_argument("--ids", default="", help="solo estos identificadores de juego, separados por comas")
    parser.add_argument("--rehacer", action="store_true")
    parser.add_argument("--plantilla", default="", help="carpeta de plantilla alternativa (instantanea)")
    parser.add_argument("--cli", default="", help="N64RecompCli.exe alternativo (copia congelada de build/Release)")
    parser.add_argument("--jugar", type=int, default=0,
                        help="prueba larga de N segundos (180 o mas) con botones automaticos; resultados en lote_juego.jsonl")
    ARGS = parser.parse_args()
    if ARGS.jugar:
        global RESULTS, SHOTS
        RESULTS = os.path.join(RELEASE, "lote_juego.jsonl")
        SHOTS = os.path.join(RELEASE, "lote_juego")
    if ARGS.cli:
        global CLI
        CLI = os.path.abspath(ARGS.cli)
    if ARGS.plantilla:
        global TEMPLATE
        TEMPLATE = os.path.abspath(ARGS.plantilla)

    os.makedirs(WORK, exist_ok=True)
    os.makedirs(OUT, exist_ok=True)
    os.makedirs(SHOTS, exist_ok=True)
    lo, hi = ARGS.desde.upper(), ARGS.hasta.upper()
    todo = [row for row in android.catalog(ARGS.carpeta)
            if lo <= os.path.basename(row[0])[0].upper() <= hi and ARGS.solo.lower() in os.path.basename(row[0]).lower()
            and (not ARGS.ids or row[1] in ARGS.ids.split(","))]
    if ARGS.ids:  # en el orden pedido: primero los prioritarios
        order = ARGS.ids.split(",")
        todo.sort(key=lambda row: order.index(row[1]))
    done = {} if ARGS.rehacer else read_results()
    pendientes = [row for row in todo if os.path.basename(row[0]) not in done]
    print("%d ROMs en el rango, %d por probar" % (len(todo), len(pendientes)), flush=True)

    ready = queue.Queue(maxsize=1)  # como mucho un .exe esperando su prueba: poco disco

    def producer():
        for rom, gid, name in pendientes:
            started = time.time()
            r, exe = build(rom, gid, name)
            ready.put((rom, name, r, exe))
            print("  compilado %s (%s) en %d s: %s" % (os.path.basename(rom), gid, time.time() - started, "ok" if exe else "FALLO"), flush=True)
        ready.put(None)

    threading.Thread(target=producer, daemon=True).start()
    while True:
        item = ready.get()
        if item is None:
            break
        rom, name, r, exe = item
        if exe:
            r.update(test(exe, name))
            remove(os.path.dirname(exe))
        r["estado"] = classify(r)
        r["captura"] = name
        save_result(r)
        print("%-52s %-14s %s" % (r["rom"][:52], r["estado"], {k: r[k] for k in ("fps_juego", "audio") if k in r}), flush=True)
    remove(WORK)
    remove(OUT)
    print("FIN", flush=True)


if __name__ == "__main__":
    main()
