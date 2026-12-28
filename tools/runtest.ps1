# Compila GenieEffect, lo abre y mide el flash con una ventana propia (ver tools/test.cpp).
#
#   -ms    duracion de la animacion en milisegundos (con 4000 se ve cada detalle)
#   -hook  1 = camino principal con la DLL, 0 = solo el de respaldo; sirve para comparar
#   -keep  valor de keep_ready
#   -round 0 = sin botones redondos
#   -cap   nocap = no graba la pantalla; para medir tiempos sin que la grabacion influya
#
# Ojo: sobrescribe build\GenieEffect.ini y deja el programa abierto con log=1.
# Los fotogramas quedan en build\*.png.
param($ms=420,$hook=1,$keep=0,$cap='cap',$round=1)
$root=Split-Path $PSScriptRoot -Parent; Set-Location $root
# Cierra la copia abierta con WM_CLOSE (0x10), no a la fuerza, para que las apps suelten la DLL.
if(Get-Process GenieEffect -ErrorAction SilentlyContinue){ Add-Type -Name W -Namespace G -MemberDefinition '[DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c,string t); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);'
  [void][G.W]::PostMessage([G.W]::FindWindow('GenieEffectMain','GenieEffect'),0x10,[IntPtr]::Zero,[IntPtr]::Zero); Start-Sleep 2 }
cmd /c .\build.cmd test; if($LASTEXITCODE){ exit 1 }
Set-Content build\GenieEffect.ini '[genie]',"duration_ms=$ms","hook=$hook","keep_ready=$keep","round_buttons=$round",'log=1'
Remove-Item build\GenieEffect.log,build\*.bmp -ErrorAction SilentlyContinue
$g=Start-Process "$root\build\GenieEffect.exe" "--tray" -PassThru; Start-Sleep 3
Set-Location build; .\test.exe $ms $cap; Start-Sleep 1; "vivo: $(-not $g.HasExited)"; Get-Content GenieEffect.log; '--- apps'; Get-Content GenieEffect.apps.log
# Convierte las hojas de fotogramas a PNG para verlas en cualquier sitio.
Add-Type -AssemblyName System.Drawing
foreach($f in Get-ChildItem *.bmp){ $b=[Drawing.Bitmap]::FromFile($f.FullName); $b.Save($f.FullName.Replace('.bmp','.png'),[Drawing.Imaging.ImageFormat]::Png); $b.Dispose() }
