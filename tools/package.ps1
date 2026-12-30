# Packs the built plugin (build.cmd's x64\Release\Plugins\LootCompare) into x64\Release\LootCompare.zip, the
# layout POE2Fixer's "Add from GitHub" and plugin manager expect: Plugins/LootCompare/LootCompare.dll and the rest,
# extracted into the POE2Fixer folder. Entry names use forward slashes; build leftovers (.exp, .lib, .pdb) stay out.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$src = Join-Path $root 'x64\Release\Plugins\LootCompare'
$zip = Join-Path $root 'x64\Release\LootCompare.zip'
if (-not (Test-Path (Join-Path $src 'LootCompare.dll'))) { throw "Not built: run build.cmd first ($src)" }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
if (Test-Path $zip) { Remove-Item $zip }
$archive = [System.IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    Get-ChildItem $src -Recurse -File | Where-Object { $_.Extension -notin '.exp', '.lib', '.pdb', '.ilk' } | ForEach-Object {
        $rel = $_.FullName.Substring($src.Length + 1).Replace('\', '/')
        $entry = "Plugins/LootCompare/$rel"
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry, 'Optimal')
        Write-Host "  $entry"
    }
} finally { $archive.Dispose() }
Write-Host "Packed: $zip"
