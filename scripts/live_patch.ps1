param(
    [string]$Device = "",
    [string]$Cmd = "",
    [string]$Theme = "",
    [string]$Touch = "",
    [string]$Settings = "",
    [string]$Screenshot = "",
    [switch]$PullDefaults
)

$ErrorActionPreference = "Stop"
$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = Split-Path -Parent $ScriptRoot
$adb = Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe"
if (-not (Test-Path $adb)) {
    $cmdObj = Get-Command adb.exe -ErrorAction SilentlyContinue
    if ($cmdObj) { $adb = $cmdObj.Source } else { throw "adb.exe not found" }
}

$Pkg = "com.ac5recomp.android"
$remoteDir = "/sdcard/Android/data/$Pkg/files"
$lastDevFile = Join-Path $RepoRoot "out/last_adb_device.txt"

function Invoke-Adb {
    param([string[]]$ArgsList)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $out = (& $adb @ArgsList 2>&1) | ForEach-Object { "$_" }
    $rc = $LASTEXITCODE
    $ErrorActionPreference = $prev
    return [PSCustomObject]@{ ExitCode = $rc; Text = ($out -join "`n").Trim(); Lines = $out }
}

function Resolve-Device {
    if ($Device -ne "") {
        $st = Invoke-Adb @("-s", $Device, "get-state")
        if ($st.ExitCode -eq 0 -and $st.Text -eq "device") { return $Device }
        if ($Device -match ":\d+$") {
            $null = Invoke-Adb @("connect", $Device)
            $st2 = Invoke-Adb @("-s", $Device, "get-state")
            if ($st2.ExitCode -eq 0 -and $st2.Text -eq "device") { return $Device }
        }
        throw "ADB device $Device is not connected (state=$($st.Text))."
    }

    if ($env:AC5_ADB_DEVICE) {
        $st = Invoke-Adb @("-s", $env:AC5_ADB_DEVICE, "get-state")
        if ($st.ExitCode -eq 0 -and $st.Text -eq "device") { return $env:AC5_ADB_DEVICE }
    }

    $devs = Invoke-Adb @("devices")
    foreach ($ln in $devs.Lines) {
        if ($ln -match "^([^\s]+)\s+device$") { return $Matches[1] }
    }

    $mdns = Invoke-Adb @("mdns", "services")
    foreach ($ln in $mdns.Lines) {
        if ($ln -match "_adb-tls-connect\._tcp\s+([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+:[0-9]+)") {
            $ep = $Matches[1]
            $null = Invoke-Adb @("connect", $ep)
            $st = Invoke-Adb @("-s", $ep, "get-state")
            if ($st.ExitCode -eq 0 -and $st.Text -eq "device") { return $ep }
        }
    }

    if (Test-Path $lastDevFile) {
        $cached = (Get-Content $lastDevFile -Raw).Trim()
        if ($cached -match ":\d+$") {
            $null = Invoke-Adb @("connect", $cached)
            $st = Invoke-Adb @("-s", $cached, "get-state")
            if ($st.ExitCode -eq 0 -and $st.Text -eq "device") { return $cached }
        }
    }

    throw "No ADB device connected or discoverable via mDNS."
}

$Device = Resolve-Device
New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot "out") | Out-Null
[System.IO.File]::WriteAllText($lastDevFile, $Device, [System.Text.UTF8Encoding]::new($false))

if ($PullDefaults) {
    $null = Invoke-Adb @("-s", $Device, "pull", "$remoteDir/ui_theme.ini", "out/ui_theme.ini")
    $null = Invoke-Adb @("-s", $Device, "pull", "$remoteDir/touch_layout.ini", "out/touch_layout.ini")
}

if ($Theme -ne "") {
    if (-not (Test-Path $Theme)) { throw "Theme file not found: $Theme" }
    $null = Invoke-Adb @("-s", $Device, "push", $Theme, "$remoteDir/ui_theme.ini")
}

if ($Touch -ne "") {
    if (-not (Test-Path $Touch)) { throw "Touch file not found: $Touch" }
    $null = Invoke-Adb @("-s", $Device, "push", $Touch, "$remoteDir/touch_layout.ini")
}

if ($Settings -ne "") {
    if (-not (Test-Path $Settings)) { throw "Settings file not found: $Settings" }
    $null = Invoke-Adb @("-s", $Device, "push", $Settings, "$remoteDir/live_settings.ini")
}

if ($Cmd -ne "") {
    $escaped = $Cmd -replace "'", "'\\''"
    $bcast = Invoke-Adb @("-s", $Device, "shell", "am broadcast -p $Pkg -a $Pkg.AGENT_CMD --es cmd '$escaped'")
    if ($bcast.ExitCode -eq 0 -and $bcast.Text -match 'data="') {
        Write-Host $bcast.Text
    } else {
        throw "AGENT_CMD broadcast failed: $($bcast.Text)"
    }
} elseif ($Theme -ne "" -or $Touch -ne "" -or $Settings -ne "") {
    $bcast = Invoke-Adb @("-s", $Device, "shell", "am broadcast -p $Pkg -a $Pkg.AGENT_CMD --es cmd 'reload'")
    if ($bcast.ExitCode -eq 0 -and $bcast.Text -match 'data="') {
        Write-Host $bcast.Text
    }
}

if ($Screenshot -ne "") {
    $parent = Split-Path -Parent $Screenshot
    if ($parent) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    Start-Sleep -Milliseconds 400
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & cmd.exe /c "`"$adb`" -s `"$Device`" exec-out screencap -p > `"$Screenshot`""
    $ErrorActionPreference = $prev
    if (-not (Test-Path $Screenshot) -or (Get-Item $Screenshot).Length -lt 1000) {
        throw "Failed to capture screenshot to $Screenshot"
    }
    Write-Host "Saved screenshot to $Screenshot ($((Get-Item $Screenshot).Length) bytes)"
}
