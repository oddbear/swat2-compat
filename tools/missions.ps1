<#
.SYNOPSIS
    Show or change which SWAT 2 missions the game lists as playable.

.DESCRIPTION
    The game records finished missions in swat.ini, section [Missions Played]:
    SM1..SM15 for the SWAT campaign and TM16..TM30 for the terrorist campaign.
    Every mission marked there is offered in the game's mission list, so
    marking missions lets you start any level for testing.

    The first change makes a backup, swat.ini.missions-backup; -Restore puts
    it back. Close the game before changing anything.

.EXAMPLE
    .\missions.ps1                      # show the current state
.EXAMPLE
    .\missions.ps1 -UnlockAll           # every mission of both campaigns
.EXAMPLE
    .\missions.ps1 -Unlock S5,S6,T3     # SWAT missions 5 and 6, terrorist mission 3
.EXAMPLE
    .\missions.ps1 -Lock T1-T15         # hide the whole terrorist campaign again
.EXAMPLE
    .\missions.ps1 -Restore             # back to the state before the first change
#>
[CmdletBinding(DefaultParameterSetName = 'Show')]
param(
    [Parameter(ParameterSetName = 'All')] [switch] $UnlockAll,
    [Parameter(ParameterSetName = 'Change')] [string[]] $Unlock = @(),
    [Parameter(ParameterSetName = 'Change')] [string[]] $Lock = @(),
    [Parameter(ParameterSetName = 'Restore')] [switch] $Restore,
    # Folder with SWAT.exe; found automatically next to the script, one level
    # up, or in the current folder.
    [string] $GameDir
)
$ErrorActionPreference = 'Stop'
trap { Write-Host $_.Exception.Message -ForegroundColor Red; exit 1 }

Add-Type -Namespace Swat2 -Name Ini -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
public static extern uint GetPrivateProfileIntW(string section, string key, int def, string file);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool WritePrivateProfileStringW(string section, string key, string value, string file);
'@

if (-not $GameDir) {
    $GameDir = @($PSScriptRoot, (Split-Path $PSScriptRoot -Parent), (Get-Location).Path) |
        Where-Object { $_ -and (Test-Path (Join-Path $_ 'SWAT.exe')) } | Select-Object -First 1
    if (-not $GameDir) { throw 'SWAT.exe not found. Put this script in the game folder (or its tools folder), or pass -GameDir.' }
}
$ini = Join-Path (Resolve-Path $GameDir) 'swat.ini'
$backup = "$ini.missions-backup"
$section = 'Missions Played'

# Mission number (1-15) per campaign -> swat.ini key.
function Get-Key([string] $side, [int] $n) { if ($side -eq 'S') { "SM$n" } else { "TM$($n + 15)" } }

function Get-Missions([string[]] $specs) {
    foreach ($spec in $specs) {
        foreach ($part in ($spec -split ',')) {
            $p = $part.Trim().ToUpper()
            if (-not $p) { continue }
            if ($p -notmatch '^([ST])(\d{1,2})(?:-([ST])?(\d{1,2}))?$') {
                throw "Unknown mission '$part'. Use S1..S15 (SWAT) or T1..T15 (terrorist), or a range like S3-S7."
            }
            $side = $Matches[1]; $from = [int]$Matches[2]; $to = if ($Matches[4]) { [int]$Matches[4] } else { $from }
            if ($Matches[3] -and $Matches[3] -ne $side) { throw "A range must stay in one campaign: '$part'." }
            if ($from -lt 1 -or $to -gt 15 -or $from -gt $to) { throw "Mission numbers go from 1 to 15: '$part'." }
            foreach ($n in $from..$to) { [pscustomobject]@{ Side = $side; Number = $n } }
        }
    }
}

function Show-State {
    if (-not (Test-Path $ini)) { Write-Host "No swat.ini yet (start the game once). No missions are marked."; return }
    foreach ($side in 'S', 'T') {
        $name = if ($side -eq 'S') { 'SWAT campaign      ' } else { 'Terrorist campaign ' }
        $marks = foreach ($n in 1..15) {
            $on = [Swat2.Ini]::GetPrivateProfileIntW($section, (Get-Key $side $n), 0, $ini) -ne 0
            if ($on) { "$side$n" } else { ('.' * "$side$n".Length) }
        }
        Write-Host ($name + ($marks -join ' '))
    }
    Write-Host "Missions shown as S/T numbers are listed in the game; dots are not."
    if (Test-Path $backup) { Write-Host "Backup from before the first change: $backup (-Restore puts it back)" }
}

function Assert-GameClosed {
    if (Get-Process -Name SWAT -ErrorAction SilentlyContinue) { throw 'SWAT 2 is running. Close the game first, then run this again.' }
}

function Save-Backup {
    if (-not (Test-Path $backup)) {
        if (Test-Path $ini) { Copy-Item $ini $backup } else { New-Item -ItemType File $backup | Out-Null }
        Write-Host "Saved a backup: $backup"
    }
}

function Set-Mission($m, [bool] $on) {
    $value = if ($on) { '1' } else { $null }   # $null removes the key, as on a fresh install
    if (-not [Swat2.Ini]::WritePrivateProfileStringW($section, (Get-Key $m.Side $m.Number), $value, $ini)) {
        throw "Could not write $ini (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))."
    }
}

switch ($PSCmdlet.ParameterSetName) {
    'Show' { Show-State }
    'All' {
        Assert-GameClosed; Save-Backup
        foreach ($m in (Get-Missions 'S1-S15', 'T1-T15')) { Set-Mission $m $true }
        Write-Host 'All missions of both campaigns are now listed in the game.'
        Show-State
    }
    'Change' {
        if (-not $Unlock -and -not $Lock) { Show-State; break }
        $on = @(Get-Missions $Unlock); $off = @(Get-Missions $Lock)
        Assert-GameClosed; Save-Backup
        foreach ($m in $on) { Set-Mission $m $true }
        foreach ($m in $off) { Set-Mission $m $false }
        Show-State
    }
    'Restore' {
        if (-not (Test-Path $backup)) { throw "No backup found ($backup): nothing has been changed by this script." }
        Assert-GameClosed
        # Put back only the mission section, so settings the game saved since stay.
        Set-Content -Path $ini -Value ((Get-Content $ini -ErrorAction SilentlyContinue | Out-String) -replace '(?ms)^\[Missions Played\].*?(?=^\[|\z)', '') -NoNewline -Encoding Ascii
        foreach ($side in 'S', 'T') {
            foreach ($n in 1..15) {
                $key = Get-Key $side $n
                $v = [Swat2.Ini]::GetPrivateProfileIntW($section, $key, 0, $backup)
                if ($v -ne 0) { [void][Swat2.Ini]::WritePrivateProfileStringW($section, $key, "$v", $ini) }
            }
        }
        Remove-Item $backup
        Write-Host 'Mission list restored to how it was before the first change.'
        Show-State
    }
}
