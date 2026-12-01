"""Compila el catalogo de ROMs a APK conservando solo el APK final.

Por cada ROM: N64RecompCli (analisis, C y proyecto Android) -> Gradle -> build/Release/apk_out/<ID>.apk, y se
borran enseguida la recompilacion y el proyecto. Es reanudable: lo ya compilado (anotado en
build/Release/lote_apk.jsonl y con su APK en disco) no se repite.

    python scripts/compilar_catalogo.py                    # todo roms/
    python scripts/compilar_catalogo.py --solo "Mario"     # solo las que contengan ese texto
    python scripts/compilar_catalogo.py --carriles 2 --rehacer

Cuando dos ROMs comparten identificador, la primera ("[!]" y .z64 antes) es <ID>.apk y las demas <ID>_2.apk...
"""
import argparse
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RELEASE = os.path.join(ROOT, "build", "Release")
CLI = os.path.join(RELEASE, "N64RecompCli.exe")
TEMPLATE = os.path.join(ROOT, "templates", "android_ndk")
APK_OUT = os.path.join(RELEASE, "apk_out")
WORK = os.path.join(RELEASE, "android_projects", "_lote")
RESULTS = os.path.join(RELEASE, "lote_apk.jsonl")
FINISHED = os.path.join(RELEASE, "lote_apk.fin")  # avisa a probar_apks_tablet.py --seguir
LOW_PRIORITY = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)  # el equipo sigue usable mientras compila
lock = threading.Lock()


def rom_id(path):
    """Game ID de la cabecera (4 bytes en 0x3B de la ROM en orden big-endian), como lo lee el Studio."""
    with open(path, "rb") as f:
        head = f.read(64)
    if len(head) < 64:
        return None
    magic = head[:4]
    if magic == b"\x37\x80\x40\x12":
        head = bytes(head[i ^ 1] for i in range(64))
    elif magic == b"\x40\x12\x37\x80":
        head = bytes(head[i ^ 3] for i in range(64))
    elif magic != b"\x80\x37\x12\x40":
        return None
    return "".join(c for c in head[0x3B:0x3F].decode("latin1") if c.isascii() and c.isalnum()) or "N64PORT"


def catalog(folder):
    """[(ruta, id, nombre del apk)] con un nombre distinto por ROM."""
    roms = [os.path.join(folder, n) for n in os.listdir(folder) if n.lower().endswith((".z64", ".n64", ".v64"))]
    # La ROM de referencia de cada ID va primero: volcado verificado y orden nativo
    roms.sort(key=lambda p: ("[!]" not in p, not p.lower().endswith(".z64"), os.path.basename(p).lower()))
    used, out = {}, []
    for path in roms:
        gid = rom_id(path)
        if not gid:
            continue
        used[gid] = used.get(gid, 0) + 1
        out.append((path, gid, gid if used[gid] == 1 else "%s_%d" % (gid, used[gid])))
    out.sort(key=lambda r: os.path.basename(r[0]).lower())
    return out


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


def folder_size(path):
    total = 0
    for base, _, files in os.walk(path):
        for name in files:
            try:
                total += os.path.getsize(os.path.join(base, name))
            except OSError:
                pass
    return total


def remove(path):
    """Borra una carpeta de trabajo; solo dentro de WORK."""
    if not os.path.abspath(path).startswith(os.path.abspath(WORK)):
        raise RuntimeError("carpeta fuera del area de trabajo: " + path)

    def writable(function, target, _):
        os.chmod(target, 0o700)
        function(target)

    for _ in range(5):
        if not os.path.exists(path):
            return
        try:
            shutil.rmtree("\\\\?\\" + os.path.abspath(path), onerror=writable)  # rutas largas de CMake
        except OSError:
            time.sleep(2)


def run(command, timeout, cwd, env=None):
    try:
        p = subprocess.run(command, cwd=cwd, capture_output=True, timeout=timeout, env=env, creationflags=LOW_PRIORITY)
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return -999, "TIEMPO AGOTADO (%d s)" % timeout


def error_tail(text):
    lines = [l.strip() for l in text.splitlines() if re.search(r"error|undefined|FAILED|ERROR|TIEMPO", l)]
    return [l[:300] for l in lines[:6]] or [l[:300] for l in text.splitlines()[-4:]]


def build(rom, gid, name, lane, jobs):
    started = time.time()
    r = {"rom": os.path.basename(rom), "id": gid, "apk": name + ".apk", "ok": False}
    base = os.path.join(WORK, "c%d" % lane)
    remove(base)
    os.makedirs(base)
    recomp, project = os.path.join(base, "rec"), os.path.join(base, "prj")
    try:
        code, out = run([CLI, "--rom", rom, "--plantilla", TEMPLATE, "--recomp", recomp, "--proyecto", project], 1500, ROOT)
        result = re.search(r"^RESULTADO (.*)$", out, re.M)
        fields = dict(re.findall(r"(\w+)=(\S+)", result.group(1))) if result else {}
        title = re.search(r"^JUEGO .*titulo=(.*)$", out, re.M)
        r["titulo"] = title.group(1).strip() if title else ""
        for key in ("funciones", "compiladas", "total", "c", "runtime", "interpretadas", "hardware", "sin_cubrir"):
            if key in fields:
                r[key] = int(fields[key])
        if code != 0 or fields.get("ok") != "1":
            r["etapa"] = fields.get("etapa", "cli")
            r["error"] = error_tail(out)
            return r
        recipe = os.path.join(project, "app", "src", "main", "cpp", "recomp")
        hooks = 0
        for n in os.listdir(recipe):
            if n.startswith("funcs") and n.endswith(".c"):
                with open(os.path.join(recipe, n), encoding="utf-8", errors="replace") as f:
                    hooks += f.read().count("n64_on_os_vi_set_event(")
        r["gancho_vi"] = hooks > 0
        gradle = re.search(r"^GRADLE (.+)$", out, re.M)
        gradle = gradle.group(1).strip() if gradle else os.path.join(project, "gradlew.bat")
        # Mas compilaciones de C a la vez que en la plantilla: aqui se reparten los nucleos entre carriles
        lists = os.path.join(project, "app", "src", "main", "cpp", "CMakeLists.txt")
        with open(lists, encoding="utf-8") as f:
            text = f.read()
        with open(lists, "w", encoding="utf-8", newline="") as f:
            f.write(re.sub(r"compile=\d+", "compile=%d" % jobs, text, count=1))
        code, out = run(["cmd.exe", "/c", gradle, "assembleDebug", "--offline", "--no-build-cache", "--console=plain",
                         "--max-workers=%d" % jobs, "-q"], 2400, project)
        apk = os.path.join(project, "app", "build", "outputs", "apk", "debug", "app-debug.apk")
        r["intermedios_mb"] = folder_size(base) >> 20
        if code != 0 or not os.path.exists(apk):
            r["etapa"] = "gradle"
            r["error"] = error_tail(out)
            return r
        os.makedirs(APK_OUT, exist_ok=True)
        target = os.path.join(APK_OUT, name + ".apk")
        shutil.move(apk, target)
        r["apk_mb"] = round(os.path.getsize(target) / 1048576, 1)
        r["ok"] = True
        return r
    except OSError as error:
        r["etapa"], r["error"] = "script", [str(error)]
        return r
    finally:
        remove(base)
        r["segundos"] = int(time.time() - started)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--roms", default=os.path.join(ROOT, "roms"))
    parser.add_argument("--solo", help="solo las ROM cuyo nombre contenga este texto")
    parser.add_argument("--carriles", type=int, default=3, help="juegos que se compilan a la vez")
    parser.add_argument("--rehacer", action="store_true", help="compilar tambien lo ya hecho")
    parser.add_argument("--solo-fallidos", action="store_true")
    parser.add_argument("--min-libre-gb", type=float, default=4.0, help="se detiene si algun disco baja de aqui")
    args = parser.parse_args()
    if not os.path.exists(CLI):
        sys.exit("Falta %s: cmake --build build --config Release" % CLI)

    if os.path.exists(FINISHED):
        os.remove(FINISHED)
    done = read_results()
    pending = queue.Queue()
    total = 0
    for rom, gid, name in catalog(args.roms):
        if args.solo and args.solo.lower() not in os.path.basename(rom).lower():
            continue
        previous = done.get(os.path.basename(rom))
        if args.solo_fallidos and (not previous or previous["ok"]):
            continue
        if not args.rehacer and not args.solo_fallidos and previous and previous["ok"] and os.path.exists(os.path.join(APK_OUT, previous["apk"])):
            continue
        pending.put((rom, gid, name))
        total += 1
    jobs = max(2, (os.cpu_count() or 4) // max(1, args.carriles))
    print("Por compilar: %d ROM, %d a la vez, %d compilaciones de C cada una" % (total, args.carriles, jobs), flush=True)
    state = {"done": 0, "failed": 0, "peak_mb": 0, "stop": False}

    def lane(index):
        while not state["stop"]:
            try:
                rom, gid, name = pending.get_nowait()
            except queue.Empty:
                return
            low = [d for d in (ROOT, os.path.expanduser("~")) if shutil.disk_usage(d).free < args.min_libre_gb * 2**30]
            if low:
                print("DETENIDO: queda menos de %.1f GB libre en %s" % (args.min_libre_gb, low[0]), flush=True)
                state["stop"] = True
                return
            r = build(rom, gid, name, index, jobs)
            with lock:
                state["done"] += 1
                state["failed"] += not r["ok"]
                state["peak_mb"] = max(state["peak_mb"], r.get("intermedios_mb", 0))
                with open(RESULTS, "a", encoding="utf-8") as f:
                    f.write(json.dumps(r, ensure_ascii=False) + "\n")
                print("%d/%d %s %s %s %ds%s" % (state["done"], total, "OK   " if r["ok"] else "FALLO", r["apk"], r["rom"], r["segundos"],
                                                "" if r["ok"] else " [%s] %s" % (r.get("etapa"), "; ".join(r.get("error", [])[:1]))),
                      flush=True)

    threads = [threading.Thread(target=lane, args=(i,)) for i in range(max(1, args.carriles))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    gradle = run([CLI, "--gradle"], 60, ROOT)[1].replace("GRADLE ", "", 1).strip()
    if gradle:
        subprocess.run(["cmd.exe", "/c", gradle, "--stop"], capture_output=True)
    remove(WORK)
    with open(FINISHED, "w") as f:
        f.write("%d\n" % state["done"])
    apks = folder_size(APK_OUT)
    print("FIN: %d compiladas, %d con fallo. apk_out: %.2f GB. Mayor proyecto intermedio: %d MB." %
          (state["done"] - state["failed"], state["failed"], apks / 2**30, state["peak_mb"]), flush=True)


if __name__ == "__main__":
    main()
