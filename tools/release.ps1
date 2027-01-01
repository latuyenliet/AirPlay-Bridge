# Usage: .\release.ps1 1.6.1 ["release note"]
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
    [string]$Note
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$utf8 = New-Object Text.UTF8Encoding $false

function Git-Run {
    & git @args
    if ($LASTEXITCODE -ne 0) { throw "git $args failed" }
}
function Read-Text($name) { [IO.File]::ReadAllText((Join-Path $PSScriptRoot $name), $utf8) }
function Write-Text($name, $text) { [IO.File]::WriteAllText((Join-Path $PSScriptRoot $name), $text, $utf8) }

$tag = "v$Version"
if (git tag -l $tag) { throw "Tag $tag already exists." }
if (git status --porcelain | Select-String '\.patch$' | Select-String '^\?\?') {
    throw 'Untracked .patch file in the repo. Move or delete it first.'
}

# 1. Version in CMakeLists.txt (the tag must match it)
$cmake = Read-Text 'CMakeLists.txt'
$pattern = '(project\(airplay_bridge VERSION )\d+\.\d+\.\d+'
if ($cmake -notmatch $pattern) { throw 'Version line not found in CMakeLists.txt' }
Write-Text 'CMakeLists.txt' ($cmake -replace $pattern, "`${1}$Version")

# 2. CHANGELOG section (the release workflow requires it)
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

# 3. Commit, tag, push
Git-Run add -A
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) { Git-Run commit -m "Release $Version" }
Git-Run tag $tag
Git-Run push origin HEAD
Git-Run push origin $tag
Write-Host "Pushed $tag. Watch the 'Release' workflow in the Actions tab."
