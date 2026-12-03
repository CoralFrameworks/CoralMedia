# ==================================================================================================
# CoralMedia dependency bootstrap
# ==================================================================================================
# Checks out every repository declared in .gitmodules at the commit the superproject pins.
#
# All of them are declared `update = none`: in the application tree those repositories are already
# built by the parent project, so a recursive `git submodule update` must not download a second copy.
# A standalone CoralMedia checkout is the opposite case -- it has nothing else to build against -- so
# this tool overrides the strategy per submodule (`-c submodule.<name>.update=checkout`) and lets the
# recursive update pull the nested repositories too (Minilog for CoralCore, zlib for libz).
#
# The pinned commit is what gets checked out, not a branch tip: the pins are what the framework was
# built and tested against. Rerunning the tool is safe -- a checkout already at its pin is left alone,
# and local changes inside a submodule are never discarded.
#
# Usage:
#   .\scripts\bootstrap.ps1
#   .\scripts\bootstrap.ps1 -Force   # replace a directory that is not a Git checkout (e.g. a copy)
# ==================================================================================================

[CmdletBinding()]
param(
    [switch]$Force
)

$ErrorActionPreference = 'Stop'

# PS 7.3+ can turn a native command's non-zero exit into a terminating error. The helpers below
# inspect $LASTEXITCODE themselves, so keep native failures as data.
if (Get-Variable -Name PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue) {
    $PSNativeCommandUseErrorActionPreference = $false
}

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$GitModules = Join-Path $Root '.gitmodules'

function Write-Step([string]$Message) {
    Write-Host $Message
}

function Fail([string]$Message) {
    throw "error: $Message"
}

function Invoke-Git {
    param([string[]]$Arguments)

    & git @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "error: git $($Arguments -join ' ') failed with exit code $LASTEXITCODE"
    }
}

function Fetch-Submodule {
    param(
        [string]$Name,
        [string]$Path
    )

    $fullPath = Join-Path $Root $Path
    $gitEntry = Join-Path $fullPath '.git'

    if ((Test-Path $fullPath) -and -not (Test-Path $gitEntry)) {
        # A fresh clone leaves an empty directory for every submodule path; there is nothing to keep.
        $entries = @(Get-ChildItem -Force -LiteralPath $fullPath -ErrorAction SilentlyContinue)
        if ($entries.Count -eq 0) {
            Remove-Item -LiteralPath $fullPath -Force
        }
        elseif ($Force) {
            Write-Step "Replacing $Path (it is not a Git checkout)"
            Remove-Item -LiteralPath $fullPath -Recurse -Force
        }
        else {
            Fail "$Path exists but is not a Git checkout; move it away or rerun with -Force"
        }
    }

    if (Test-Path $gitEntry) {
        Write-Step "Updating $Path"
    }
    else {
        Write-Step "Fetching $Path"
    }

    # `-c` is a git-wide option, not a `submodule` one: it has to precede the subcommand.
    Invoke-Git -Arguments @(
        '-c', "submodule.$Name.update=checkout",
        'submodule', 'update', '--init', '--recursive', '--', $Path)

    # A directory that was populated by copying files can come with a git directory whose index does
    # not match the checkout (`git submodule update` accepts it but leaves every file "deleted"). An
    # explicit -Force resets the submodule and its nested ones to the pinned commit; without it the
    # tool only reports the disagreement instead of discarding someone's changes.
    if ($Force) {
        Invoke-Git -Arguments @('-C', $fullPath, 'reset', '--hard', '--quiet')
        Invoke-Git -Arguments @('-C', $fullPath, 'clean', '-xdff', '--quiet')
        Invoke-Git -Arguments @('-C', $fullPath, 'submodule', 'foreach', '--recursive',
            'git reset --hard --quiet && git clean -xdff --quiet')
    }
    elseif (@(& git -C $fullPath status --porcelain).Count -gt 0) {
        Write-Step "  warning: $Path has local changes or a stale index; rerun with -Force to reset it"
    }
}

if (-not (Test-Path $GitModules)) {
    Fail "no .gitmodules in $Root"
}

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Fail 'git is required'
}

Push-Location $Root
try {
    $entries = & git config -f $GitModules --get-regexp '^submodule\..*\.path$' 2>$null
    if ($LASTEXITCODE -ne 0) {
        Fail "no submodules are declared in $GitModules"
    }

    foreach ($entry in @($entries)) {
        if ([string]::IsNullOrWhiteSpace($entry)) {
            continue
        }

        # entry is `submodule.<name>.path <relative path>`; split only at the first space.
        $parts = $entry -split ' ', 2
        if ($parts.Count -lt 2) {
            Fail "cannot parse .gitmodules entry: $entry"
        }

        $name = $parts[0].Substring('submodule.'.Length)
        $name = $name.Substring(0, $name.Length - '.path'.Length)
        Fetch-Submodule -Name $name -Path $parts[1]
    }
}
finally {
    Pop-Location
}

Write-Step ''
Write-Step 'Dependencies are ready.'
Write-Step '  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release'
Write-Step '  cmake --build build'
Write-Step '  ctest --test-dir build --output-on-failure'
