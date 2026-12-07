param([Parameter(Mandatory=$true)][string]$LibraryPath,
      [Parameter(Mandatory=$true)][string]$Address,
      [UInt16]$Port = 48443)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Run under PowerShell 7 (.NET 8 or newer).' }
# A DLL built with UWP /MD needs its installed App CRT outside a package graph.
$framework = Get-AppxPackage Microsoft.VCLibs.140.00 | Where-Object Architecture -eq X64 | Select-Object -First 1
if ($framework) { $env:PATH = $framework.InstallLocation + ';' + $env:PATH }
Add-Type -Path (Join-Path $PSScriptRoot 'ListenerRuntimeTest.cs')
[ListenerRuntimeTest]::Run([IO.Path]::GetFullPath($LibraryPath), $Address, $Port)
