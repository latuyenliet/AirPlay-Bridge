# Usage: .\tools\release.ps1                 next patch version
#        .\tools\release.ps1 -Bump minor     (or major)
# Pulls, picks the version, builds the installer here and publishes it to GitHub Releases.
# Needs: Visual Studio C++, CMake, Inno Setup 6, GitHub CLI (gh auth login).
param(
    [ValidateSet('patch', 'minor', 'major')][string]$Bump = 'patch',
    [string]$Note
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$utf8 = New-Object Text.UTF8Encoding $false

function Check($what) { if ($LASTEXITCODE -ne 0) { throw "$what failed" } }
function Read-Text($name) { [IO.File]::ReadAllText((Join-Path $root $name), $utf8) }
function Write-Text($name, $text) { [IO.File]::WriteAllText((Join-Path $root $name), $text, $utf8) }

# 0. Fail early if a tool is missing
foreach ($tool in 'git', 'gh') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH." }
}
$iscc = @(
    (Get-Command ISCC -ErrorAction SilentlyContinue).Source
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 (ISCC.exe) not found.' }
# Visual Studio with the C++ tools, and a CMake that knows this VS version
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = if (Test-Path $vswhere) {
    & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json |
        ConvertFrom-Json | Select-Object -First 1
}
if (-not $vs) {
    throw 'No Visual Studio C++ tools. Install: winget install Microsoft.VisualStudio.2022.BuildTools --override "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive"'
}
$major = [int]$vs.installationVersion.Split('.')[0]
$generator = @{ 16 = 'Visual Studio 16 2019'; 17 = 'Visual Studio 17 2022'; 18 = 'Visual Studio 18 2026' }[$major]
if (-not $generator) { throw "Unsupported Visual Studio version $major." }
$cmakeDir = Join-Path $vs.installationPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
if (Test-Path (Join-Path $cmakeDir 'cmake.exe')) { $env:Path = "$cmakeDir;$env:Path" }
foreach ($tool in 'cmake', 'ctest') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found." }
}
Write-Host "Using $generator"

gh auth status; Check 'gh auth status (run: gh auth login)'

git pull --ff-only --tags; Check 'git pull'

# The version: highest v* tag + 1. A higher number already in CMakeLists.txt wins.
$pattern = '(project\(airplay_bridge VERSION )(\d+\.\d+\.\d+)'
$released = @(git tag -l 'v*' | Where-Object { $_ -match '^v\d+\.\d+\.\d+$' } |
    ForEach-Object { [version]$_.Substring(1) } | Sort-Object -Descending)
$atHead = git tag --points-at HEAD -l 'v*' | Select-Object -First 1
$current = [regex]::Match((Read-Text 'CMakeLists.txt'), $pattern).Groups[2].Value
if (-not $current) { throw 'Version line not found in CMakeLists.txt' }
if ($atHead) {
    $Version = $atHead.Substring(1)    # publishing failed last time: same version
} elseif (-not $released -or [version]$current -gt $released[0]) {
    $Version = $current
} else {
    $v = $released[0]
    $Version = switch ($Bump) {
        'major' { "$($v.Major + 1).0.0" }
        'minor' { "$($v.Major).$($v.Minor + 1).0" }
        default { "$($v.Major).$($v.Minor).$($v.Build + 1)" }
    }
}
$tag = "v$Version"
Write-Host "Releasing $tag"
if (git status --porcelain | Select-String '\.patch$' | Select-String '^\?\?') {
    throw 'Untracked .patch file in the repo. Move or delete it first.'
}

# 1. Version in CMakeLists.txt
$cmake = Read-Text 'CMakeLists.txt'
Write-Text 'CMakeLists.txt' ($cmake -replace $pattern, "`${1}$Version")

# 2. CHANGELOG section, also used as the release notes
$log = Read-Text 'CHANGELOG.md'
if (-not $log.Contains("## [$Version]")) {
    $lines = @()
    if ($Note) {
        $lines = @("- $Note")
    } else {
        $last = git tag -l 'v*' --sort=-v:refname | Select-Object -First 1
        if ($last) { $lines = @(git log "$last..HEAD" --format='- %s') }
        if (-not $lines) { $lines = @("- Release $Version") }
    }
    $section = "## [$Version] - $(Get-Date -Format yyyy-MM-dd)`n`n$($lines -join "`n")`n`n"
    $at = $log.IndexOf('## [')
    if ($at -lt 0) { $at = $log.Length }
    Write-Text 'CHANGELOG.md' $log.Insert($at, $section)
}

# 3. Build, test, package (nothing is pushed if this fails)
git submodule update --init --recursive; Check 'submodule update'
$sub = 'third_party/airplay2-sender-cpp'
if (-not (git -C $sub status --porcelain)) {
    git -C $sub apply ../../patches/upstream-airplay2-sender-cpp.patch; Check 'upstream patch'
}
# A cache left by another generator cannot be reused
if ((Test-Path 'build/CMakeCache.txt') -and
    -not (Select-String -Path 'build/CMakeCache.txt' -Pattern "CMAKE_GENERATOR:INTERNAL=$generator" -SimpleMatch -Quiet)) {
    Remove-Item build -Recurse -Force
}
cmake -S . -B build -G $generator -A x64; Check 'cmake configure'
cmake --build build --config Release --parallel; Check 'build'
ctest --test-dir build -C Release --output-on-failure; Check 'tests'
& $iscc "/DAppVersion=$Version" installer\airplay-bridge.iss; Check 'installer'
$setup = "dist/AirPlay-Bridge-Setup-v$Version.exe"
if (-not (Test-Path $setup)) { throw "$setup was not created." }

# 4. Commit, tag, push. The release is published from this PC, so drop the CI one.
if (Test-Path 'release.ps1') { git rm -q --ignore-unmatch release.ps1; Check 'git rm' }
if (Test-Path '.github/workflows/release.yml') {
    git rm -q .github/workflows/release.yml; Check 'git rm'
}
git add -A; Check 'git add'
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) { git commit -m "Release $Version"; Check 'commit' }
if (-not (git tag -l $tag)) { git tag $tag; Check 'tag' }
git push origin HEAD; Check 'push'
git push origin $tag; Check 'push tag'

# 5. GitHub release with the installer
$section = [regex]::Match((Read-Text 'CHANGELOG.md'),
    "(?s)## \[$([regex]::Escape($Version))\][^\n]*\n(.*?)(?=\n## \[|$)").Groups[1].Value.Trim()
$hash = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
Write-Text 'dist/release-notes.md' "$section`n`nSHA-256: ``$hash```n"
$repo = git remote get-url origin
gh release create $tag $setup --repo $repo --title $tag --notes-file dist/release-notes.md; Check 'gh release create'
Write-Host "Done: $setup"
