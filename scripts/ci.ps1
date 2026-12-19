# Local S31 gates. No hardware, repository configuration or user environment changes.
param(
    [ValidateSet('fast', 'full', 'release', 'frontend', 'compat', 'wave1-suspend', 'wave1-xip')][string]$Mode = 'fast',
    [string]$Version = ''
)
$ErrorActionPreference = 'Stop'
$tools = if ($env:IDF_TOOLS_PATH) { $env:IDF_TOOLS_PATH } else { 'C:\Espressif\tools' }
$venv = if ($env:IDF_PYTHON_ENV_PATH) { $env:IDF_PYTHON_ENV_PATH } else { Join-Path $tools 'python\v6.1\venv' }
$python = Join-Path $venv 'Scripts\python.exe'
if (!(Test-Path -LiteralPath $python)) { $python = 'python.exe' }
$arguments = @('-B', '-X', 'utf8', (Join-Path $PSScriptRoot 'ci_s31.py'), $Mode.ToLowerInvariant())
if ($Version) { $arguments += $Version }
& $python @arguments
exit $LASTEXITCODE
