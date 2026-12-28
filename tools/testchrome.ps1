# Mide el efecto en una app real: abre Chrome (o Edge) con un perfil temporal, sin tocar el tuyo.
# Ejecuta antes runtest.ps1: compila test.exe y deja GenieEffect abierto con log=1.
param($ms=420)
$root=Split-Path $PSScriptRoot -Parent; Set-Location "$root\build"
$exe='C:\Program Files\Google\Chrome\Application\chrome.exe','C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe' | Where-Object { Test-Path $_ } | Select-Object -First 1
$prof=Join-Path $env:TEMP 'genie-test-profile'
# Pagina de un solo color para que el medidor distinga la ventana del fondo gris.
Set-Content genie.html '<title>GenieChrome</title><body style="margin:0;background:rgb(30,90,200)">'
"navegador: $exe"
$p=Start-Process $exe -PassThru -ArgumentList "--user-data-dir=`"$prof`"",'--no-first-run','--no-default-browser-check',"--app=`"file:///$($root.Replace('\','/'))/build/genie.html`""; Start-Sleep 5
Remove-Item GenieEffect.log -ErrorAction SilentlyContinue
.\test.exe $ms cap GenieChrome; Start-Sleep 1; Get-Content GenieEffect.log
[void]$p.CloseMainWindow(); Start-Sleep 2; Remove-Item genie.html
Remove-Item $prof -Recurse -Force -ErrorAction SilentlyContinue
