# Compila, activa los botones redondos y ejecuta tools/testbuttons.cpp. Sobrescribe build\GenieEffect.ini.
$root=Split-Path $PSScriptRoot -Parent; Set-Location $root
Add-Type -Name W -Namespace G -MemberDefinition '[DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c,string t); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);'
if(Get-Process GenieEffect -ErrorAction SilentlyContinue){ [void][G.W]::PostMessage([G.W]::FindWindow('GenieEffectMain','GenieEffect'),0x10,[IntPtr]::Zero,[IntPtr]::Zero); Start-Sleep 2 }
cmd /c .\build.cmd test; if($LASTEXITCODE){ exit 1 }
Set-Content build\GenieEffect.ini '[genie]','duration_ms=420','round_buttons=1','log=1'
Remove-Item build\*.bmp,build\*.log -ErrorAction SilentlyContinue
$g=Start-Process "$root\build\GenieEffect.exe" '--tray' -PassThru; Start-Sleep 3
Set-Location build; .\testbuttons.exe; "vivo: $(-not $g.HasExited) responde: $($g.Responding)"
# Apps reales: Chrome con un perfil temporal, una carpeta en el Explorador y la Calculadora.
$chrome='C:\Program Files\Google\Chrome\Application\chrome.exe'; $prof=Join-Path $env:TEMP 'genie-test-profile'
if(Test-Path $chrome){ $c=Start-Process $chrome -PassThru -ArgumentList "--user-data-dir=`"$prof`"",'--no-first-run','--no-default-browser-check','about:blank'; Start-Sleep 5; $h=(Get-Process chrome | Where-Object { $_.Id -eq $c.Id }).MainWindowTitle; .\testbuttons.exe look - $h app_chrome.bmp; [void]$c.CloseMainWindow() }
explorer.exe "$root\docs"; Start-Sleep 3; .\testbuttons.exe look CabinetWClass - app_explorador.bmp
$calc=Get-Process CalculatorApp -ErrorAction SilentlyContinue; Start-Process calc.exe; Start-Sleep 3; .\testbuttons.exe look ApplicationFrameWindow Calculadora app_calculadora.bmp; if(!$calc){ Stop-Process -Name CalculatorApp -ErrorAction SilentlyContinue }
Start-Sleep 1; Remove-Item $prof -Recurse -Force -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.Drawing
foreach($f in Get-ChildItem *.bmp){ $b=[Drawing.Bitmap]::FromFile($f.FullName); $b.Save($f.FullName.Replace('.bmp','.png'),[Drawing.Imaging.ImageFormat]::Png); $b.Dispose() }
