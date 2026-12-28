# Compila y mide el flash con una ventana propia. Uso: runtest.ps1 [-ms 420] [-hook 1] [-keep 0] [-cap nocap]
param($ms=420,$hook=1,$keep=0,$cap='cap')
$root="$env:USERPROFILE\CLionProjects\GenieEffect"; Set-Location $root
if(Get-Process GenieEffect -ErrorAction SilentlyContinue){ Add-Type -Name W -Namespace G -MemberDefinition '[DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c,string t); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);'
  [void][G.W]::PostMessage([G.W]::FindWindow('GenieEffectMain','GenieEffect'),0x10,[IntPtr]::Zero,[IntPtr]::Zero); Start-Sleep 2 }
cmd /c .\build.cmd test; if($LASTEXITCODE){ exit 1 }
Set-Content build\GenieEffect.ini '[genie]',"duration_ms=$ms","hook=$hook","keep_ready=$keep",'log=1'
Remove-Item build\GenieEffect.log,build\*.bmp -ErrorAction SilentlyContinue
$g=Start-Process "$root\build\GenieEffect.exe" -PassThru; Start-Sleep 3
Set-Location build; .\test.exe $ms $cap; Start-Sleep 1; "vivo: $(-not $g.HasExited)"; Get-Content GenieEffect.log; '--- apps'; Get-Content GenieEffect.apps.log
Add-Type -AssemblyName System.Drawing
foreach($f in Get-ChildItem *.bmp){ $b=[Drawing.Bitmap]::FromFile($f.FullName); $b.Save($f.FullName.Replace('.bmp','.png'),[Drawing.Imaging.ImageFormat]::Png); $b.Dispose() }
