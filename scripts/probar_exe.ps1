# Arranca un .exe del puerto de Windows unos segundos, le da Start / A un par de veces y comprueba que sigue vivo y
# que la ventana pinta: guarda tres capturas reducidas y escribe una linea JSON con el resultado.
#
#   powershell -NoProfile -File scripts\probar_exe.ps1 -Exe <juego.exe> -ShotDir <carpeta> -Name <nombre> [-Seconds 22]
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$ShotDir,
    [Parameter(Mandatory = $true)][string]$Name,
    [int]$Seconds = 22,
    [switch]$SinTeclas,  # solo capturar: para ver titulos que cualquier boton salta
    [int]$Jugar = 0      # prueba larga de N segundos: el runtime pulsa los botones solo (N64_AUTOPLAY)
)
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public class Win {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
"@
[Win]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force -Path $ShotDir | Out-Null
$env:N64_LOG = '1'
if ($Jugar -gt 0) { $env:N64_AUTOPLAY = '1'; $SinTeclas = $true; $Seconds = $Jugar } else { $env:N64_AUTOPLAY = $null }
$p = Start-Process -FilePath $Exe -WorkingDirectory (Split-Path $Exe) -PassThru
$t0 = Get-Date
function Elapsed { ((Get-Date) - $t0).TotalSeconds }
function WaitUntil([double]$t) { while ((Elapsed) -lt $t -and -not $p.HasExited) { Start-Sleep -Milliseconds 100 } }

for ($i = 0; $i -lt 60 -and -not $p.HasExited; ++$i) { $p.Refresh(); if ($p.MainWindowHandle -ne [IntPtr]::Zero) { break }; Start-Sleep -Milliseconds 250 }

# Si alguien esta usando el PC, Windows no cede el foco: sin esta comprobacion las teclas irian a su ventana.
# Cada pulsacion omitida porque el juego no esta delante se cuenta en 'sin_foco'
$script:sinFoco = 0
function InFront([IntPtr]$h) {
    [Win]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 250
    if ([Win]::GetForegroundWindow() -eq $h) { return $true }
    $script:sinFoco++
    return $false
}

function Take([string]$label) {
    if ($p.HasExited) { return $null }
    $p.Refresh()
    $h = $p.MainWindowHandle
    if ($h -eq [IntPtr]::Zero) { return $null }
    $r = New-Object Win+RECT
    if (-not [Win]::GetClientRect($h, [ref]$r)) { return $null }
    $w = $r.R - $r.L; $hgt = $r.B - $r.T
    if ($w -lt 16 -or $hgt -lt 16) { return $null }
    $bmp = New-Object System.Drawing.Bitmap $w, $hgt
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    # Se pide la imagen a la propia ventana (cliente + contenido de GPU): vale aunque este tapada y nunca recoge otras
    $hdc = $g.GetHdc()
    $ok = [Win]::PrintWindow($h, $hdc, 3)
    $g.ReleaseHdc($hdc)
    $g.Dispose()
    if (-not $ok) { $bmp.Dispose(); return $null }
    $small = New-Object System.Drawing.Bitmap 480, 360
    $g2 = [System.Drawing.Graphics]::FromImage($small)
    $g2.InterpolationMode = 'HighQualityBilinear'
    $g2.DrawImage($bmp, 0, 0, 480, 360)
    $g2.Dispose()
    $small.Save((Join-Path $ShotDir "$Name-$label.jpg"), [System.Drawing.Imaging.ImageFormat]::Jpeg)
    # 64 x 48 en gris para medir brillo, contraste y cambio entre capturas
    $tiny = New-Object System.Drawing.Bitmap 64, 48
    $g3 = [System.Drawing.Graphics]::FromImage($tiny)
    $g3.DrawImage($small, 0, 0, 64, 48)
    $g3.Dispose()
    $gray = New-Object 'double[]' (64 * 48)
    $sum = 0.0
    for ($y = 0; $y -lt 48; ++$y) { for ($x = 0; $x -lt 64; ++$x) {
        $c = $tiny.GetPixel($x, $y); $v = 0.299 * $c.R + 0.587 * $c.G + 0.114 * $c.B
        $gray[$y * 64 + $x] = $v; $sum += $v } }
    $mean = $sum / (64 * 48)
    $var = 0.0
    foreach ($v in $gray) { $var += ($v - $mean) * ($v - $mean) }
    $bmp.Dispose(); $small.Dispose(); $tiny.Dispose()
    return @{ mean = [math]::Round($mean, 1); std = [math]::Round([math]::Sqrt($var / $gray.Length), 1); gray = $gray }
}
function Press([string]$keys) { if (-not $SinTeclas -and -not $p.HasExited -and (InFront $p.MainWindowHandle)) { [System.Windows.Forms.SendKeys]::SendWait($keys) } }

$serie = @()
if ($Jugar -gt 0) {
    for ($t = 15; $t -le $Seconds -and -not $p.HasExited; $t += 15) {
        WaitUntil $t
        $s = Take ('t{0:d3}' -f $t)
        if ($s) { $serie += $s }
    }
    $s1 = $null; $s2 = $null; $s3 = $null
    if ($serie.Count) { $s1 = $serie[0]; $s2 = $serie[[int][math]::Floor($serie.Count / 2)]; $s3 = $serie[-1] }
} else {
    WaitUntil 7
    $s1 = Take 'a'
    Press '{ENTER}'; WaitUntil ($Seconds * 0.45)
    Press 'x'; WaitUntil ($Seconds * 0.6)
    Press '{ENTER}'; WaitUntil ($Seconds * 0.75)
    $s2 = Take 'b'
    Press 'x'; WaitUntil ($Seconds * 0.95)
    $s3 = Take 'c'
    WaitUntil $Seconds
}

$alive = -not $p.HasExited
$exit = $null
if (-not $alive) { $exit = $p.ExitCode }
else { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 500 }

function ImageDiff($a, $b) {
    if (-not $a -or -not $b) { return $null }
    $t = 0.0; for ($i = 0; $i -lt $a.gray.Length; ++$i) { $t += [math]::Abs($a.gray[$i] - $b.gray[$i]) }
    return [math]::Round($t / $a.gray.Length, 1)
}
$crash = Join-Path (Split-Path $Exe) 'crash.txt'
$result = [ordered]@{
    nombre = $Name; vivo = $alive; salida = $exit
    brillo = @($s1, $s2, $s3 | ForEach-Object { if ($_) { $_.mean } else { $null } })
    contraste = @($s1, $s2, $s3 | ForEach-Object { if ($_) { $_.std } else { $null } })
    cambio_ab = ImageDiff $s1 $s2; cambio_bc = ImageDiff $s2 $s3
    sin_foco = $script:sinFoco
    serie_brillo = @($serie | ForEach-Object { $_.mean })
    serie_contraste = @($serie | ForEach-Object { $_.std })
    crash = if (Test-Path $crash) { (Get-Content $crash -Raw).Trim() } else { '' }
}
$result | ConvertTo-Json -Compress
