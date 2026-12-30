# Diagnostico de los cierres por monton corrupto (0xC0000374). El volcado que guarda Windows no lleva la memoria dinamica,
# asi que no se puede ver que se escribio encima del bloque danado. Esto arranca un port bajo cdb con el monton normal (-hd,
# como al jugar) y, si se rompe, deja un volcado completo y las pilas de todos los hilos. No cambia ajustes de Windows.
# El volcado lleva la memoria del juego: es solo para este equipo.
#   powershell -File scripts\capturar_monton.ps1 -Exe <port.exe> [-Segundos 300] [-Carpeta <salida>]
# Los simbolos salen solo de la cache local: sin -y, cdb los baja del servidor de Microsoft.
# Respeta N64_GUION, N64_AUTOPLAY y N64_LOG si ya estan puestas.
param(
    [Parameter(Mandatory)][string]$Exe,
    [int]$Segundos = 300,
    [string]$Carpeta = ""
)
$cdb = "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
if (-not (Test-Path $cdb)) { throw "Falta cdb (Debugging Tools for Windows): $cdb" }
$Exe = (Resolve-Path $Exe).Path
if (-not $Carpeta) { $Carpeta = Join-Path $PSScriptRoot "..\build\tmp\monton" }
New-Item -ItemType Directory -Force $Carpeta | Out-Null
$base = Join-Path (Resolve-Path $Carpeta).Path ("{0}_{1:yyyyMMdd_HHmmss}" -f [IO.Path]::GetFileNameWithoutExtension($Exe), (Get-Date))
@"
sxd av
sxd eh
sxe c0000374
g
.echo ===STOP===
.lastevent
.dump /ma /o "$base.dmp"
.ecxr
k 60
!heap -s
~*k 30
q
"@ | Set-Content -Encoding ascii "$base.cdb"
$p = Start-Process -FilePath $cdb -ArgumentList "-y `"cache*C:\ProgramData\dbg\sym`" -G -hd -cf `"$base.cdb`" `"$Exe`"" -WorkingDirectory (Split-Path $Exe) `
    -PassThru -WindowStyle Minimized -RedirectStandardOutput "$base.log"
$inicio = Get-Date
while (-not $p.HasExited -and ((Get-Date) - $inicio).TotalSeconds -lt $Segundos) { Start-Sleep -Milliseconds 500 }
if (-not $p.HasExited) {
    # Se cierra solo el juego que ha lanzado este cdb
    Get-CimInstance Win32_Process -Filter "ParentProcessId=$($p.Id)" | Where-Object { $_.ExecutablePath -eq $Exe } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
    if (-not $p.WaitForExit(120000)) { Stop-Process -Id $p.Id -Force }
}
if (Test-Path "$base.dmp") { "SE ROMPIO: $base.dmp y $base.log" }
else { "sin fallo en {0} s (registro: {1}.log)" -f [int]((Get-Date) - $inicio).TotalSeconds, $base }
