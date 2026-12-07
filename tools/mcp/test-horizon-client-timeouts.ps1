param([Parameter(Mandatory)][string]$Address)
$ErrorActionPreference = 'Stop'
if ('HorizonMcpTransport' -as [type]) { throw 'Run this fixture in a fresh PowerShell process.' }
Add-Type -Path @((Join-Path $PSScriptRoot 'HorizonMcpTransport.cs'), (Join-Path $PSScriptRoot 'HorizonMcpTimeoutFixture.cs'))
[HorizonMcpTimeoutFixture]::Run($Address)
