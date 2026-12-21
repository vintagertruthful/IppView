param([string]$Box, [string]$Output)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $Box).ProviderPath.TrimEnd('\')
$target = [IO.Path]::GetFullPath($Output).TrimEnd('\')
if ($target -match '[^\x20-\x7e]') { throw 'Choose an ASCII output path for MSVC and Ninja.' }
if ($target -eq $root -or $target.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Choose a build directory outside the delivery box.'
}
[IO.Directory]::CreateDirectory($target) | Out-Null

function Set-BuildInputJunction([string]$Name, [string]$Source) {
    $aliasPath = Join-Path $target $Name
    if (!(Test-Path -LiteralPath $aliasPath)) {
        try { New-Item -ItemType Junction -Path $aliasPath -Target $Source -ErrorAction Stop | Out-Null }
        catch { if (!(Test-Path -LiteralPath $aliasPath)) { throw } }
    }
    $item = Get-Item -LiteralPath $aliasPath
    if ($item.LinkType -ne 'Junction' -or @($item.Target)[0].TrimEnd('\') -ne $Source) {
        throw 'The output directory already contains inputs from a different source. Choose another directory.'
    }
}

Set-BuildInputJunction -Name inputs -Source $root
$m1 = $env:IPPVIEW_M1_CORE
if (!$m1) { $m1 = Join-Path $root '..\..\new-decoder2\core' }
if (!(Test-Path -LiteralPath (Join-Path $m1 'decoder.hpp'))) {
    throw 'Set IPPVIEW_M1_CORE to the existing IppView M1 core directory.'
}
Set-BuildInputJunction -Name m1-core -Source (Resolve-Path -LiteralPath $m1).ProviderPath
$decoder = $env:IPPVIEW_IPPSTILL_SOURCE
if (!$decoder) {
    $sibling = Join-Path (Split-Path -LiteralPath $root) 'new-decoder'
    if (Test-Path -LiteralPath (Join-Path $sibling 'heif_view.cpp')) { $decoder = $sibling }
}
if ($decoder) {
    $decoder = (Resolve-Path -LiteralPath $decoder).ProviderPath.TrimEnd('\')
    if (!(Test-Path -LiteralPath (Join-Path $decoder 'heif_view.cpp'))) {
        throw 'IPPVIEW_IPPSTILL_SOURCE must contain heif_view.cpp.'
    }
    Set-BuildInputJunction -Name ippstill-inputs -Source $decoder
}
