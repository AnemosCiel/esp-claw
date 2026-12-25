param([ValidateSet('fast')][string]$Mode = 'fast')
$ErrorActionPreference = 'Stop'
$tools = if ($env:IDF_TOOLS_PATH) { $env:IDF_TOOLS_PATH } else { 'C:\Espressif\tools' }
$venv = if ($env:IDF_PYTHON_ENV_PATH) { $env:IDF_PYTHON_ENV_PATH } else { Join-Path $tools 'python\v6.1\venv' }
$python = Join-Path $venv 'Scripts\python.exe'
if (!(Test-Path -LiteralPath $python)) { $python = 'python.exe' }
& $python -B -X utf8 (Join-Path $PSScriptRoot 'ci_s31.py')
exit $LASTEXITCODE
