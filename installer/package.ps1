param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [string]$InnoCompiler,
    [string]$TestIsolation,
    [switch]$Release,
    [Parameter(Mandatory)][ValidateSet("Win10","Win11")][string]$Edition,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '../release')
)
$ErrorActionPreference = 'Stop'
$version = '0.5.14'
$box = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$build = (Resolve-Path -LiteralPath (Join-Path $BuildDirectory $Edition)).Path
$cache = Join-Path $build 'app-x64/CMakeCache.txt'
if (!(Select-String -LiteralPath $cache -Pattern "^IPPVIEW_EDITION:[^=]+=$Edition$" -Quiet)) {
    throw "Expected an x64 $Edition build."
}
$packageName = if ($Release) { "IppView-$version-$Edition" } else { "IppView-$version-dev-$Edition" }
$output = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).FullName
$work = [IO.Directory]::CreateDirectory((Join-Path $build 'package-input')).FullName
$utf8 = [Text.UTF8Encoding]::new($true)
$retiredCodecs = @('codecs\7zxa.dll', 'codecs\heif.dll', 'codecs\libde265.dll', 'codecs\dav1d.dll')
$retiredLicenses = @(
    'licenses\LibRaw-0.22.3.tar.gz',
    'licenses\7-Zip-LICENSE.txt', 'licenses\7zxa-LGPL-2.1.txt', 'licenses\GPL-3.0-for-LGPL-3.0.txt',
    'licenses\libheif-COPYING.txt', 'licenses\libde265-COPYING.txt',
    'licenses\dav1d-COPYING.txt', 'licenses\libavif-LICENSE.txt',
    'licenses\libultrahdr-LICENSE.txt', 'licenses\libultrahdr-Adobe-NOTICE.txt',
    'licenses\libultrahdr-image_io-LICENSE.txt', 'licenses\libultrahdr-modp_b64-LICENSE.txt'
)
$rustLicenseFolder = 'licenses\resvg\rust-std'
$rustReports = @('COPYRIGHT.html', 'COPYRIGHT-library.html')
Add-Type -AssemblyName System.IO.Compression
$arch = 'x64'
$stage = Join-Path $build "portable-$arch"
$payload = @('ippview.exe', 'LICENSE', 'THIRD-PARTY-NOTICES.md',
    'codecs\ippview-archive-reader.exe', 'codecs\ippview-codecs.dll', 'codecs\ippview-raw.dll')
$payload += Get-ChildItem -LiteralPath (Join-Path $stage 'licenses') -File -Recurse |
    ForEach-Object { [IO.Path]::GetRelativePath($stage, $_.FullName) } |
    Where-Object { $_ -notmatch '^(licenses)[\\/](Tesseract|Tessdata-Fast|Leptonica)-LICENSE\.txt$' -and
        ($_.Replace('/', '\') -notin $retiredLicenses) }
$files = [ordered]@{}
foreach ($relative in $payload) {
    $files[$relative.Replace('/', '\')] = (Resolve-Path -LiteralPath (Join-Path $stage $relative)).Path
}
foreach ($notice in 'CDDL', 'COPYRIGHT', 'NOTICES', 'SOURCE') {
    if (!$files.Contains("licenses\LibRaw-$notice.txt")) { throw "Missing LibRaw $notice" }
}
$rawSource = $files['licenses\LibRaw-0.23.0-Snapshot202611-a8f6488.tar.gz']
if (!$rawSource -or (Get-FileHash -LiteralPath $rawSource).Hash -ne '7e01918f571d3a8275015825eeb01fa6c6db4b948475f165d6e8de35ace60c85') {
    throw 'Missing or incorrect LibRaw source archive.'
}
$reports = @($rustReports | ForEach-Object { "$rustLicenseFolder\$_" } | Where-Object { $files.Contains($_) })
$notices = [IO.File]::ReadAllText($files['THIRD-PARTY-NOTICES.md'])
if ($reports) {
    $reportZip = Join-Path $work "rust-copyright-$arch.zip"
    $reportStream = [IO.File]::Create($reportZip)
    $reportArchive = [IO.Compression.ZipArchive]::new($reportStream, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($relative in $reports) {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($reportArchive, $files[$relative],
                [IO.Path]::GetFileName($relative), [IO.Compression.CompressionLevel]::SmallestSize)
            $files.Remove($relative)
        }
    } finally { $reportArchive.Dispose() }
    $files["$rustLicenseFolder\COPYRIGHT.zip"] = $reportZip
    $notices = $notices.TrimEnd() + "`r`n`r`n" + 'Rust 的 HTML 版权报告保存在 `licenses/resvg/rust-std/COPYRIGHT.zip`。可解压后在浏览器中打开原文。' + "`r`n"
}
$noticesFile = Join-Path $work "THIRD-PARTY-NOTICES-$arch.md"
[IO.File]::WriteAllText($noticesFile, $notices, $utf8)
$files['THIRD-PARTY-NOTICES.md'] = $noticesFile

function Assert-IppViewAmd64([string]$Path) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid executable $Path" }
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Only AMD64 executables may be packaged. Check the payload or installer stub. $Path"
        }
    } finally { $reader.Dispose() }
}
foreach ($file in $files.Values) {
    if ($file -match '\.(exe|dll)$') { Assert-IppViewAmd64 $file }
}
$zip = Join-Path $output "$packageName-portable-$arch.zip"
$pendingZip = $zip + '.' + [Guid]::NewGuid().ToString('N')
try {
    $archive = [IO.Compression.ZipFile]::Open($pendingZip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($relative in $files.Keys) {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $files[$relative], $relative.Replace('\', '/'),
                [IO.Compression.CompressionLevel]::SmallestSize)
        }
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $stage 'portable.flag'), 'portable.flag')
    } finally { $archive.Dispose() }
    Move-Item -LiteralPath $pendingZip -Destination $zip -Force
} finally {
    if (Test-Path -LiteralPath $pendingZip) { Remove-Item -LiteralPath $pendingZip }
}

if (!$InnoCompiler) { return }
$compiler = (Resolve-Path -LiteralPath $InnoCompiler).Path
$sourceList = [Collections.Generic.List[string]]::new()
foreach ($relative in $files.Keys) {
    $parent = [IO.Path]::GetDirectoryName($relative)
    $to = if ($parent) { '{app}\' + $parent } else { '{app}' }
    $sourceList.Add('Source: "' + $files[$relative].Replace('{','{{') + '"; DestDir: "' + $to +
        '"; DestName: "' + [IO.Path]::GetFileName($relative) + '"; Flags: ignoreversion')
}

# One list drives both the page and registry entries. Never modify UserChoice.
$groups = @(
    'jpg jpeg jpe jfif png apng gif webp bmp dib tif tiff ico svg svgz heic heif hif avif avifs jxl jxr psd tga',
    'cr2 cr3 nef nrw arw sr2 srf dng raf rw2 orf pef srw ptx rwl 3fr kdc erf mef iiq fff',
    'psb dds emf wmf jp2 jpf j2k j2c jpc hdr rgbe exr pfm fits fit fts heics heifs hdp wdp cur ani',
    'qoi pbm pgm ppm pnm pam pcx dcx sgi rgb rgba bw ras sun icns xbm xpm jng mng'
)
$controls = [Collections.Generic.List[string]]::new()
$registry = [Collections.Generic.List[string]]::new()
$seen = [Collections.Generic.HashSet[string]]::new()
for ($g = 0; $g -lt $groups.Count; $g++) {
    $names = $groups[$g].Split(' ')
    if ($names.Count -gt 24) { throw 'Too many formats on one page.' }
    foreach ($ext in $names) {
        if ($ext -notmatch '^[a-z0-9]+$' -or !$seen.Add($ext)) { throw "Invalid extension $ext" }
        $i = $controls.Count
        $controls.Add("AddFormat($i, $g, '$ext');")
        $cap = 'Root: HKA; Subkey: "{#Caps}\FileAssociations"; ValueName: ".' + $ext + '"; '
        $typed = '{#Prog}.' + $ext
        $key = 'Root: HKA; Subkey: "{#Classes}' + $typed
        $when = "; Check: UseTyped($i)"
        # Match fileTypeName in file_associations.cpp, including the legacy JPEG/TIFF aliases.
        $format = switch ($ext) {
            { $_ -in 'jpg','jpe','jfif' } { 'JPEG' }
            'tif' { 'TIFF' }
            default { $ext.ToUpperInvariant() }
        }
        $kind = switch ($ext) {
            'ico' { 'FileIcon' }
            { $_ -in 'cur','ani' } { 'FileCursor' }
            default { 'Image' }
        }
        $label = 'ValueType: string; ValueData: "' + $format + ' {cm:' + $kind + '}"'
        $registry.Add($key + '"; ' + $label + $when)
        $registry.Add($key + '"; ValueName: "FriendlyTypeName"; ' + $label + $when)
        $registry.Add($key + '\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "IppView"' + $when)
        $registry.Add($key + '\Application"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: """{app}\ippview.exe"",0"' + $when)
        $registry.Add($key + '\DefaultIcon"; ValueType: expandsz; ValueData: "{code:ShellImageIcon}"' + $when)
        $registry.Add($key + '\shell\open\command"; ValueType: string; ValueData: """{app}\ippview.exe"" ""%1"""' + $when)

        $handler = '{code:Handler|' + $i + '}'
        $typeEntry = 'Root: HKA; Subkey: "{#Classes}.' + $ext + '"; '
        $registry.Add($typeEntry + "Flags: uninsdeletekeyifempty; Check: Selected($i)")
        $typeEntry += 'ValueName: ""; '
        # Migrate only our own mapping. Other viewers keep their system file type.
        $value = 'ValueType: string; ValueData: "' + $handler + '"; '
        $registry.Add($typeEntry + $value + "Check: Selected($i) and OwnsType('$ext')")
        $registry.Add($typeEntry + $value + "Flags: createvalueifdoesntexist; Check: Selected($i)")
        $registry.Add($typeEntry + "Flags: deletevalue dontcreatekey; Check: not Selected($i) and OwnsType('$ext')")
        $registry.Add($cap + $value + "Flags: uninsdeletevalue; Check: Selected($i)")
        $registry.Add($cap + "Flags: deletevalue dontcreatekey; Check: not Selected($i)")
        $open = 'Root: HKA; Subkey: "{#Classes}.' + $ext + '\OpenWithProgids"; ValueName: "'
        $registry.Add($open + $handler + '"; ValueType: string; ValueData: ""; Flags: uninsdeletevalue uninsdeletekeyifempty; Check: Selected(' + $i + ')')
        $registry.Add($open + '{#Prog}"; Flags: deletevalue dontcreatekey; Check: not UseShared(' + $i + ')')
        $registry.Add($open + $typed + '"; Flags: deletevalue dontcreatekey; Check: not UseTyped(' + $i + ')')
    }
}
if ($seen.Count -ne 86) { throw 'Incorrect extension count.' }
$defines = @("/DEdition=$Edition", "/DAppIcon=$box\source\src\resources\ippview-fluent.ico", "/DDestination=$work")
foreach ($entry in @{Payload=$sourceList; RegistryEntries=$registry; Controls=$controls}.GetEnumerator()) {
    $include = Join-Path $work ($entry.Key + '.inc')
    [IO.File]::WriteAllLines($include, [string[]]$entry.Value, $utf8)
    $defines += "/D$($entry.Key)=$include"
}
$baseName = "$packageName-setup-$arch"
if ($TestIsolation) {
    if ($TestIsolation -cnotmatch '^IppViewQA-[a-zA-Z0-9]{6,32}$') { throw 'Invalid isolation key.' }
    $baseName = "$TestIsolation-$Edition"
    $defines += "/DIsolation=$TestIsolation"
}
$pending = 'installer-' + [guid]::NewGuid().ToString('N')
$candidate = Join-Path $work "$pending.exe"
try {
    & $compiler /Qp @defines "/DBundleName=$pending" (Join-Path $PSScriptRoot 'ippview.iss')
    if ($LASTEXITCODE) { throw "Inno Setup failed for $Edition." }
    Assert-IppViewAmd64 $candidate
    Move-Item -LiteralPath $candidate -Destination (Join-Path $output "$baseName.exe") -Force
} finally {
    if (Test-Path -LiteralPath $candidate) { Remove-Item -LiteralPath $candidate }
}
