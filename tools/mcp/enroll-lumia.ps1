param(
    [Parameter(Mandatory=$true)][string]$PackageFullName,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [ValidateSet('enroll','revoke')][string]$Operation = 'enroll',
    [string]$Address = '192.168.1.157',
    [ValidateRange(1,65535)][int]$Port = 8443,
    [string]$PowerShell7 = 'pwsh.exe',
    [ValidateRange(10,300)][int]$TimeoutSeconds = 90
)
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -ne 5) { throw 'Use Windows PowerShell 5.1 with the existing Lumia portal helper.' }
. (Join-Path $env:LOCALAPPDATA 'lumia-device-portal\portal.ps1')
$public = Join-Path ([IO.Path]::GetTempPath()) ('mcp-public-' + [guid]::NewGuid().ToString('N') + '.json')
$package = [uri]::EscapeDataString($PackageFullName)
$folder = '%5CLocalState'
$endpoint = "/api/filesystem/apps/file?knownfolderid=LocalAppData&packagefullname=$package&path=$folder"
Invoke-LumiaPortal -Path "$endpoint&filename=mcp-enrollment-public.json" -OutFile $public
$generator = Join-Path $PSScriptRoot 'create-enrollment.ps1'
& $PowerShell7 -NoProfile -File $generator -PublicFile $public -OutputDirectory $OutputDirectory -Operation $Operation -Address $Address -Port $Port
if ($LASTEXITCODE -ne 0) { throw "Enrollment generator failed: $LASTEXITCODE" }
$id = (Get-Content -LiteralPath (Join-Path $OutputDirectory 'request-id.txt') -Raw).Trim()
Invoke-LumiaPortal -Method POST -Path "$endpoint&extract=false" -UploadFiles @((Join-Path $OutputDirectory 'mcp-enrollment.json')) | Out-Null
Invoke-LumiaPortal -Method POST -Path "$endpoint&extract=false" -UploadFiles @((Join-Path $OutputDirectory 'mcp-enrollment.commit')) | Out-Null
$deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
do {
    Start-Sleep -Seconds 2
    try {
        $result = Invoke-LumiaPortal -Path "$endpoint&filename=mcp-enrollment-result.json" | ConvertFrom-Json
        if ($result.id -ceq $id) {
            if (($Operation -eq 'enroll' -and $result.status -ceq 'enrolled') -or ($Operation -eq 'revoke' -and $result.status -ceq 'revoked')) {
                if ($Operation -eq 'revoke') {
                    Write-Output 'Device confirmed legacy desktop bearer revoked; separately authorized OAuth clients may remain active.'
                } else {
                    Write-Output 'Device confirmed legacy desktop authorization enrolled; listener connectivity is not yet verified.'
                }
                return
            }
            throw "Device rejected enrollment: $($result.status)"
        }
    } catch {
        if ($_.Exception.Message -like 'Device rejected enrollment:*') { throw }
    }
} while ([DateTime]::UtcNow -lt $deadline)
throw 'Timed out waiting for the app to confirm the encrypted enrollment request.'
