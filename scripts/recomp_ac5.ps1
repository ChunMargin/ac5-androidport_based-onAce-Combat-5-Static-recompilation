param(
    [Parameter(Mandatory = $true)]
    [string]$ElfPath,
    [string]$OutDir = "generated"
)

$ErrorActionPreference = "Stop"

$ExpectedSize = 3634092
$ExpectedSha256 = "C3594227605307806592416DBD723BF5771952E279EE281A40DA305426667385"

if (-not (Test-Path -LiteralPath $ElfPath -PathType Leaf)) {
    throw "File not found: $ElfPath"
}

$Item = Get-Item -LiteralPath $ElfPath
if ($Item.Length -ne $ExpectedSize) {
    throw "Size mismatch for '$ElfPath': got $($Item.Length) bytes, expected $ExpectedSize bytes (SLUS_208.51 NTSC-U)."
}

$Hash = (Get-FileHash -LiteralPath $ElfPath -Algorithm SHA256).Hash.ToUpperInvariant()
if ($Hash -ne $ExpectedSha256) {
    throw "SHA256 mismatch for '$ElfPath': got $Hash, expected $ExpectedSha256 (SLUS_208.51 NTSC-U)."
}

Write-Host "Verified SLUS_208.51 ($ExpectedSize bytes, SHA256 $Hash)" -ForegroundColor Green

$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot
try {
    $env:PYTHONPATH = Join-Path $RepoRoot "tools"
    & python -m ps2recomp $ElfPath -o $OutDir `
        --ida-db config/ida_db.json `
        --ida-seeds config/ida_seeds.json `
        --symbols config/sdk_symbols.json `
        --symbols config/manual_symbols.json `
        --overrides config/overrides.json `
        --hooks config/hooks.json

    if ($LASTEXITCODE -ne 0) {
        throw "ps2recomp failed with exit code $LASTEXITCODE"
    }

    Write-Host "Successfully generated recompiled C sources in '$OutDir'." -ForegroundColor Green
}
finally {
    Pop-Location
}
