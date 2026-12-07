param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
# Source is kept outside the checkout and never stages private application data.
$revision = '7bea48e5e850ab4cafbe68d3765cdaba13a86d6f'
if (-not (Test-Path -LiteralPath (Join-Path $OutputDirectory '.git'))) {
    & git clone https://www.bearssl.org/git/BearSSL $OutputDirectory
    if ($LASTEXITCODE) { throw 'BearSSL clone failed.' }
}
& git -C $OutputDirectory checkout --detach $revision
if ($LASTEXITCODE) { throw 'BearSSL revision checkout failed.' }
$actual = (& git -C $OutputDirectory rev-parse HEAD).Trim()
if ($actual -ne $revision) { throw 'Unexpected BearSSL revision.' }
if (& git -C $OutputDirectory status --porcelain --untracked-files=no) { throw 'BearSSL source has local modifications.' }
Write-Output $OutputDirectory
