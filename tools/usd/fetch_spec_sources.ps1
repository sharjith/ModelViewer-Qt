# Fetches the authoritative USD / MaterialX / Apple documents recorded in research/usd/USD_SOURCES.md into the ignored folder out/usd-spec/
# and writes out/usd-spec/MANIFEST.txt (URL, bytes, SHA-256, retrieval time). The documents are third-party material and stay local; only the
# records in research/usd/ are tracked.
#
#   powershell -ExecutionPolicy Bypass -File tools/usd/fetch_spec_sources.ps1            # download what is missing, then write the manifest
#   powershell -ExecutionPolicy Bypass -File tools/usd/fetch_spec_sources.ps1 -HashOnly  # only rewrite the manifest

param([switch]$HashOnly)

$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$dest = Join-Path $root 'out\usd-spec'
New-Item -ItemType Directory -Force $dest | Out-Null

$materialX = 'https://raw.githubusercontent.com/AcademySoftwareFoundation/MaterialX/v1.39.4'
$files = @(
    @('openusd\skel_schema_overview.html', 'https://openusd.org/release/api/_usd_skel__schema_overview.html'),
    @('openusd\skel_intro.html', 'https://openusd.org/release/api/_usd_skel__intro.html'),
    @('openusd\skel_api_intro.html', 'https://openusd.org/release/api/_usd_skel__a_p_i__intro.html'),
    @('openusd\skel_object_model.html', 'https://openusd.org/release/api/_usd_skel__o_m.html'),
    @('openusd\SkinningOM.md.html', 'https://openusd.org/files/SkinningOM.md.html'),
    @('openusd\glossary.html', 'https://openusd.org/release/glossary.html'),
    @('openusd\usd_shade_page_front.html', 'https://openusd.org/release/api/usd_shade_page_front.html'),
    @('openusd\usd_mtlx_page_front.html', 'https://openusd.org/release/api/usd_mtlx_page_front.html'),
    @('openusd\spec_usdpreviewsurface.html', 'https://openusd.org/release/spec_usdpreviewsurface.html'),
    @('openusd\spec_usdz.html', 'https://openusd.org/release/spec_usdz.html'),
    @('openusd\tut_usd_tutorials.html', 'https://openusd.org/release/tut_usd_tutorials.html'),
    @('materialx\StandardNodes.md', "$materialX/documents/Specification/MaterialX.StandardNodes.md"),
    @('materialx\Specification.md', "$materialX/documents/Specification/MaterialX.Specification.md"),
    @('materialx\PBRSpec.md', "$materialX/documents/Specification/MaterialX.PBRSpec.md"),
    @('materialx\mx_hsv.glsl', "$materialX/libraries/stdlib/genglsl/lib/mx_hsv.glsl"),
    @('materialx\stdlib_defs.mtlx', "$materialX/libraries/stdlib/stdlib_defs.mtlx"),
    @('apple\usd-schemas-for-ar.md', 'https://developer.apple.com/documentation/usd/usd-schemas-for-ar.md'),
    @('apple\validating-usd-files.md', 'https://developer.apple.com/documentation/usd/validating-usd-files.md'),
    @('apple\shadergraph-realitykit.md', 'https://developer.apple.com/documentation/shadergraph/realitykit.md'),
    @('apple\unlit-surface-realitykit.md', 'https://developer.apple.com/documentation/shadergraph/realitykit/unlit-surface-(realitykit).md'),
    @('aousd\usd-core-specification.html', 'https://aousd.org/usd-core-specification')
)
$repos = @(
    @('aousd\specifications-public', 'https://github.com/aousd/specifications-public.git'),
    @('aousd\core-spec-supplemental-public', 'https://github.com/aousd/core-spec-supplemental-public.git')
)

if (-not $HashOnly) {
    foreach ($f in $files) {
        $path = Join-Path $dest $f[0]
        if (Test-Path $path) { continue }
        New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
        Invoke-WebRequest -Uri $f[1] -UseBasicParsing -TimeoutSec 120 -UserAgent 'Mozilla/5.0 (research-fetch)' -OutFile $path
    }
    foreach ($r in $repos) {
        $path = Join-Path $dest $r[0]
        if (-not (Test-Path $path)) { git clone --depth 1 $r[1] $path }
    }
}

$lines = @("USD research sources, written $(Get-Date -Format 'yyyy-MM-dd HH:mm')", '')
foreach ($f in $files) {
    $path = Join-Path $dest $f[0]
    if (Test-Path $path) {
        $item = Get-Item $path
        $lines += ('{0}  {1} bytes  sha256 {2}  {3}' -f $f[0], $item.Length, (Get-FileHash $path -Algorithm SHA256).Hash.ToLower(), $f[1])
    } else { $lines += "$($f[0])  MISSING" }
}
foreach ($r in $repos) {
    $path = Join-Path $dest $r[0]
    if (Test-Path $path) { $lines += ('{0}  commit {1}  {2}' -f $r[0], (git -C $path rev-parse HEAD), $r[1]) } else { $lines += "$($r[0])  MISSING" }
}
# the OpenUSD source the application links (schema.usda files hold the attribute documentation); local, in the vcpkg build tree
$schemas = Get-ChildItem (Join-Path $root 'vcpkg\buildtrees\usd\src') -Recurse -Filter schema.usda -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match 'usd(Skel|Shade|Geom|Lux)' }
foreach ($s in $schemas) {
    $lines += ('{0}  {1} bytes  sha256 {2}' -f $s.FullName.Substring($root.Path.Length + 1), $s.Length, (Get-FileHash $s.FullName -Algorithm SHA256).Hash.ToLower())
}
$lines | Set-Content (Join-Path $dest 'MANIFEST.txt') -Encoding utf8
$lines
