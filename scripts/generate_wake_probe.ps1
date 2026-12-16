# SPDX-License-Identifier: Apache-2.0
# Offline, fixed SAPI fixtures only. UTF-8 BOM for Windows PowerShell 5.1.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$fixtures = @(
    @{ Name='wake'; Text='千问大小姐'; Bytes=68160; SHA256='6361E22D03CBD9A7F4B43C7FAE1EE7340DCBAAED84B47E2D8FBABDF753F1F838' }
    @{ Name='control'; Text='今天天气很好'; Bytes=76000; SHA256='A81D32F7D65873EA7BB9E54B68E2CB6B57E40D8BE89417ECEE8F1CB85E9F2201' }
    @{ Name='pause'; Text='暂停'; Bytes=47040; SHA256='17903F1F2894006CCED77EAE1B7C42F823C9912211054486245EE76B483135DB' }
)
$dir = Join-Path $PSScriptRoot '..\.ci\wake-probe'
$null = [IO.Directory]::CreateDirectory($dir)
$voice = New-Object -ComObject SAPI.SpVoice
$voice.Voice = $voice.GetVoices('Name=Microsoft Huihui Desktop').Item(0)
$voice.Rate = 0
$voice.Volume = 100
$format = New-Object -ComObject SAPI.SpAudioFormat
$format.Type = 18 # SAFT16kHz16BitMono
$sha = [Security.Cryptography.SHA256]::Create()
try {
    foreach ($fixture in $fixtures) {
        $stream = New-Object -ComObject SAPI.SpMemoryStream
        $stream.Format = $format
        $voice.AllowAudioOutputFormatChangesOnNextSet = $false
        $voice.AudioOutputStream = $stream
        $wave = $voice.AudioOutputStream.Format.GetWaveFormatEx()
        if ($wave.FormatTag -ne 1 -or $wave.Channels -ne 1 -or
            $wave.SamplesPerSec -ne 16000 -or $wave.BitsPerSample -ne 16) {
            throw 'Unexpected SAPI PCM format'
        }
        $null = $voice.Speak($fixture.Text, 16) # synchronous plain text to memory
        $pcm = $stream.GetData()
        $hash = [BitConverter]::ToString($sha.ComputeHash($pcm)).Replace('-', '')
        if ($pcm.Length -ne $fixture.Bytes -or $hash -ne $fixture.SHA256) {
            throw "Unexpected Huihui fixture $($fixture.Name) bytes=$($pcm.Length) SHA256=$hash"
        }
        $path = Join-Path $dir "qr_probe_$($fixture.Name).pcm"
        [IO.File]::WriteAllBytes($path, $pcm)
        Write-Output "$path bytes=$($pcm.Length) SHA256=$hash"
    }
} finally {
    $sha.Dispose()
}
