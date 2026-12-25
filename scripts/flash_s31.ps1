param(
    [string]$Port = 'COM4',
    [int]$Baud = 921600,
    [int]$WatchSec = 15,
    [string]$App = ''
)
$ErrorActionPreference = 'Stop'
$tools = if ($env:IDF_TOOLS_PATH) { $env:IDF_TOOLS_PATH } else { 'C:\Espressif\tools' }
$venv = if ($env:IDF_PYTHON_ENV_PATH) { $env:IDF_PYTHON_ENV_PATH } else { Join-Path $tools 'python\v6.1\venv' }
$python = Join-Path $venv 'Scripts\python.exe'
if (!(Test-Path -LiteralPath $python)) { $python = 'python.exe' }
$argsList = @('-B', '-X', 'utf8', (Join-Path $PSScriptRoot 'flash_s31.py'), '--port', $Port, '--baud', $Baud, '--watch', $WatchSec)
if ($App) { $argsList += @('--app', $App) }
& $python @argsList
exit $LASTEXITCODE
