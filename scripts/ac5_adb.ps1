param(
    [Parameter(Position = 0)]
    [ValidateSet("status", "cmd", "ui-dump", "audit-ui", "bench", "tap-control", "pad", "screenshot", "logcat", "build-deploy", "help")]
    [string]$Action = "help",

    [Parameter(Position = 1)]
    [string]$Arg1 = "",

    [string]$Device = "",
    [string]$Command = "",
    [string]$Control = "",
    [int]$DurationMs = 150,
    [int]$Seconds = 10,
    [int]$Lines = 120,
    [int]$ServerPort = 0,
    [string]$OutDir = "out/ui_audit",
    [string]$OutFile = "",
    [switch]$CaptureScreenshots,
    [switch]$NoPhases,
    [switch]$Release,
    [switch]$Stub,
    [switch]$Static,
    [switch]$Launch
)

$ErrorActionPreference = "Stop"

$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = Split-Path -Parent $ScriptRoot
$Pkg = "com.ac5recomp.android"
$Activity = "$Pkg/.AC5Activity"
$RemoteDir = "/sdcard/Android/data/$Pkg/files"
$LastDevFile = Join-Path $RepoRoot "out/last_adb_device.txt"

function Get-AdbPath {
    $candidates = @(
        (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe"),
        (Join-Path $env:USERPROFILE "AppData\Local\Android\Sdk\platform-tools\adb.exe")
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    $cmd = Get-Command adb.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw "adb.exe not found. Ensure Android SDK platform-tools is installed."
}

function Invoke-AdbRaw {
    param([string[]]$AdbArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $out = (& $script:Adb @AdbArgs 2>&1) | ForEach-Object { "$_" }
    $rc = $LASTEXITCODE
    $ErrorActionPreference = $prev
    return [PSCustomObject]@{
        ExitCode = $rc
        Text     = ($out -join "`n").Trim()
        Lines    = $out
    }
}

function Show-Usage {
    @"
AC5 Android Autonomous ADB CLI (scripts/ac5_adb.ps1)

Usage:
  .\scripts\ac5_adb.ps1 <action> [options]

Actions:
  status                         Check ADB connection, app PID, and query AGENT_CMD status JSON
  cmd "<cmd>"                    Send synchronous command (e.g. "ui mode settings", "preset 2")
  ui-dump                        Dump full UI state, layout validation, and all control coordinates
  audit-ui [-CaptureScreenshots] Test native + 20:9 + 16:9 + 4:3 landscape across game/settings/touch_editor
  bench [-Seconds 10] [-NoPhases] [-OutFile <path>]
                                 Run timed perf start/stop session and collect CPU/GPU/VRAM/RSS telemetry JSON
  tap-control -Control <KEY>     Resolve exact coordinates from ui-dump and tap/hold via adb input swipe
  pad "<pad_cmd>"                Inject DualShock 2 pad command (e.g. "press start 150", "stick left 0.5 0 400")
  screenshot [-OutFile <path>]   Capture verified PNG screenshot via adb exec-out screencap
  logcat [-Lines 120]            Non-blocking logcat dump filtered for AC5Recomp/AC5Agent/SDL/vulkan
  build-deploy [-Release] [-Launch] [-Stub]
                                 Auto-set JAVA_HOME, build APK, install via adb, and launch/verify
  help                           Show this help

  -Device <serial>               Target specific ADB serial or IP:port
  -ServerPort <port>             Override ANDROID_ADB_SERVER_PORT (e.g. 5038 to bypass port-5037 conflicts)

Device Discovery Order:
  1. -Device <serial> or `$env:AC5_ADB_DEVICE
  2. Online device from 'adb devices'
  3. Wireless ADB auto-discovery via 'adb mdns services' (_adb-tls-connect._tcp)
  4. Cached serial in out/last_adb_device.txt
"@ | Write-Host
}

function Resolve-AdbDevice {
    param([string]$Explicit)
    $target = if ($Explicit) { $Explicit } elseif ($env:AC5_ADB_DEVICE) { $env:AC5_ADB_DEVICE } else { "" }

    if ($target) {
        $st = Invoke-AdbRaw @("-s", $target, "get-state")
        if ($st.ExitCode -eq 0 -and $st.Text -eq "device") {
            return $target
        }
        if ($target -match ":\d+$") {
            $null = Invoke-AdbRaw @("connect", $target)
            $st2 = Invoke-AdbRaw @("-s", $target, "get-state")
            if ($st2.ExitCode -eq 0 -and $st2.Text -eq "device") {
                return $target
            }
        }
        throw "Specified ADB device '$target' is not reachable (state: $($st.Text))."
    }

    $devs = Invoke-AdbRaw @("devices")
    $online = @()
    foreach ($ln in $devs.Lines) {
        if ($ln -match "^([^\s]+)\s+device$") {
            $online += $Matches[1]
        }
    }
    if ($online.Count -ge 1) {
        $chosen = $online[0]
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LastDevFile) | Out-Null
        [System.IO.File]::WriteAllText($LastDevFile, $chosen, [System.Text.UTF8Encoding]::new($false))
        return $chosen
    }

    $mdns = Invoke-AdbRaw @("mdns", "services")
    foreach ($ln in $mdns.Lines) {
        if ($ln -match "_adb-tls-connect\._tcp\s+([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+:[0-9]+)") {
            $ep = $Matches[1]
            $null = Invoke-AdbRaw @("connect", $ep)
            $st = Invoke-AdbRaw @("-s", $ep, "get-state")
            if ($st.ExitCode -eq 0 -and $st.Text -eq "device") {
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LastDevFile) | Out-Null
                [System.IO.File]::WriteAllText($LastDevFile, $ep, [System.Text.UTF8Encoding]::new($false))
                return $ep
            }
        }
    }

    if (Test-Path $LastDevFile) {
        $cached = (Get-Content $LastDevFile -Raw).Trim()
        if ($cached -match ":\d+$") {
            $null = Invoke-AdbRaw @("connect", $cached)
            $st = Invoke-AdbRaw @("-s", $cached, "get-state")
            if ($st.ExitCode -eq 0 -and $st.Text -eq "device") {
                return $cached
            }
        }
    }

    return $null
}

function Invoke-AgentBroadcast {
    param(
        [string]$Dev,
        [string]$CmdText
    )
    $escaped = $CmdText -replace "'", "'\\''"
    $shellCmd = "am broadcast -p $Pkg -a $Pkg.AGENT_CMD --es cmd '$escaped'"
    $res = Invoke-AdbRaw @("-s", $Dev, "shell", $shellCmd)
    if ($res.ExitCode -ne 0) {
        return [PSCustomObject]@{ ok = $false; error = "adb_broadcast_failed"; raw = $res.Text }
    }
    $rawLine = ($res.Lines | Where-Object { $_ -match "Broadcast completed:" } | Select-Object -Last 1)
    if (-not $rawLine) {
        return [PSCustomObject]@{ ok = $false; error = "no_broadcast_completion"; raw = $res.Text }
    }
    $idx = $rawLine.IndexOf('data="')
    if ($idx -ge 0) {
        $sub = $rawLine.Substring($idx + 6)
        $lastQ = $sub.LastIndexOf('"')
        $jsonStr = if ($lastQ -ge 0) { $sub.Substring(0, $lastQ) } else { $sub }
        if ($jsonStr -match '^\{.*\}$') {
            try {
                return ($jsonStr | ConvertFrom-Json)
            } catch {
                return [PSCustomObject]@{ ok = $false; error = "json_parse_error"; raw = $jsonStr }
            }
        }
    }
    if ($rawLine -match "result=-1" -or $rawLine -notmatch 'data="') {
        return [PSCustomObject]@{ ok = $false; error = "receiver_not_registered_or_app_stopped"; raw = $rawLine }
    }
    return [PSCustomObject]@{ ok = $false; error = "unexpected_broadcast_output"; raw = $rawLine }
}

function Save-VerifiedScreenshot {
    param(
        [string]$Dev,
        [string]$Path
    )
    $dir = Split-Path -Parent $Path
    if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    Start-Sleep -Milliseconds 350
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & cmd.exe /c "`"$($script:Adb)`" -s `"$Dev`" exec-out screencap -p > `"$Path`""
    $rc = $LASTEXITCODE
    $ErrorActionPreference = $prev
    if ($rc -ne 0 -or -not (Test-Path $Path)) {
        throw "screencap failed for $Path (exit=$rc)"
    }
    $info = Get-Item $Path
    if ($info.Length -lt 1024) {
        throw "Screenshot $Path too small ($($info.Length) bytes)"
    }
    $hdr = New-Object byte[] 4
    $fs = [System.IO.File]::OpenRead($Path)
    try { $null = $fs.Read($hdr, 0, 4) } finally { $fs.Close() }
    if ($hdr[0] -ne 0x89 -or $hdr[1] -ne 0x50 -or $hdr[2] -ne 0x4E -or $hdr[3] -ne 0x47) {
        throw "Captured file $Path is not a valid PNG image."
    }
    return $info.Length
}

function Find-Jdk21Home {
    if ($env:JAVA_HOME -and (Test-Path (Join-Path $env:JAVA_HOME "bin\java.exe"))) {
        return $env:JAVA_HOME
    }
    $dirs = Get-ChildItem "C:\Program Files\Eclipse Adoptium\jdk-21*" -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($dirs) { return $dirs.FullName }
    $javaCmd = Get-Command java.exe -ErrorAction SilentlyContinue
    if ($javaCmd) {
        return (Split-Path -Parent (Split-Path -Parent $javaCmd.Source))
    }
    return $null
}

if ($Action -eq "help") {
    Show-Usage
    exit 0
}

if ($ServerPort -gt 0) {
    $env:ANDROID_ADB_SERVER_PORT = "$ServerPort"
}
$script:Adb = Get-AdbPath

if ($Action -eq "build-deploy") {
    $jdk = Find-Jdk21Home
    if ($jdk) { $env:JAVA_HOME = $jdk }
    $androidDir = Join-Path $RepoRoot "android"
    $gradlew = Join-Path $androidDir "gradlew.bat"
    $gradleTask = if ($Release) { "assembleRelease" } else { "assembleDebug" }
    $gradleArgs = @($gradleTask)
    if ($Stub) { $gradleArgs += "-Pps2AndroidStub=ON" }
    if ($Static) { $gradleArgs += "-Pps2Cleanroom=OFF" }

    Write-Host "Building $gradleTask (JAVA_HOME=$($env:JAVA_HOME))..."
    Push-Location $androidDir
    try {
        & $gradlew @gradleArgs
        if ($LASTEXITCODE -ne 0) { throw "Gradle $gradleTask failed (exit=$LASTEXITCODE)" }
    } finally {
        Pop-Location
    }

    $apkRel = if ($Release) {
        "android\app\build\outputs\apk\release\app-release.apk"
    } else {
        "android\app\build\outputs\apk\debug\app-debug.apk"
    }
    $apkPath = Join-Path $RepoRoot $apkRel
    if (-not (Test-Path $apkPath)) { throw "Built APK not found at $apkPath" }
    Write-Host "APK ready: $apkPath ($((Get-Item $apkPath).Length) bytes)"

    $dev = Resolve-AdbDevice $Device
    if (-not $dev) {
        Write-Host '{"ok":false,"built":true,"installed":false,"error":"no_adb_device_connected"}'
        exit 0
    }
    Write-Host "Installing APK onto $dev..."
    $inst = Invoke-AdbRaw @("-s", $dev, "install", "-r", $apkPath)
    Write-Host $inst.Text
    if ($inst.ExitCode -ne 0) { throw "adb install failed" }

    if ($Launch) {
        $null = Invoke-AdbRaw @("-s", $dev, "shell", "am", "force-stop", $Pkg)
        $null = Invoke-AdbRaw @("-s", $dev, "shell", "am", "start", "-n", $Activity)
        $ready = $null
        for ($i = 0; $i -lt 12; $i++) {
            Start-Sleep -Milliseconds 500
            $rsp = Invoke-AgentBroadcast -Dev $dev -CmdText "status"
            if ($rsp.ok) { $ready = $rsp; break }
        }
        if ($ready) {
            Write-Host ($ready | ConvertTo-Json -Depth 6 -Compress)
        } else {
            Write-Host '{"ok":false,"installed":true,"launched":true,"error":"agent_status_timeout"}'
        }
    }
    exit 0
}

$dev = Resolve-AdbDevice $Device
if (-not $dev) {
    $diag = [PSCustomObject]@{
        ok     = $false
        error  = "no_adb_device_connected"
        hint   = "Connect USB or Wireless Debugging (adb pair / adb connect <ip:port>), or pass -Device <serial>."
    }
    Write-Output ($diag | ConvertTo-Json -Compress)
    exit 0
}

switch ($Action) {
    "status" {
        $pidRes = Invoke-AdbRaw @("-s", $dev, "shell", "pidof", $Pkg)
        $appPid = if ($pidRes.ExitCode -eq 0 -and $pidRes.Text) { $pidRes.Text } else { $null }
        if (-not $appPid) {
            Write-Output ([PSCustomObject]@{
                ok      = $false
                device  = $dev
                running = $false
                error   = "app_not_running"
            } | ConvertTo-Json -Compress)
            exit 0
        }
        $rsp = Invoke-AgentBroadcast -Dev $dev -CmdText "status"
        $rsp | Add-Member -NotePropertyName "device" -NotePropertyValue $dev -Force
        Write-Output ($rsp | ConvertTo-Json -Depth 6)
    }

    "cmd" {
        $c = if ($Command) { $Command } else { $Arg1 }
        if (-not $c) { throw "Provide command string via -Command or positional argument." }
        $rsp = Invoke-AgentBroadcast -Dev $dev -CmdText $c
        Write-Output ($rsp | ConvertTo-Json -Depth 6)
        if (-not $rsp.ok) { exit 1 }
    }

    "pad" {
        $c = if ($Command) { $Command } else { $Arg1 }
        if (-not $c) { throw "Provide pad subcommand (e.g. 'press start 150')." }
        $rsp = Invoke-AgentBroadcast -Dev $dev -CmdText "pad $c"
        Write-Output ($rsp | ConvertTo-Json -Depth 6)
        if (-not $rsp.ok) { exit 1 }
    }

    "ui-dump" {
        $rsp = Invoke-AgentBroadcast -Dev $dev -CmdText "ui dump"
        if (-not $rsp.ok) {
            Write-Output ($rsp | ConvertTo-Json -Depth 5)
            exit 1
        }
        New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot "out") | Out-Null
        $localJson = Join-Path $RepoRoot "out/agent_state.json"
        $null = Invoke-AdbRaw @("-s", $dev, "pull", "$RemoteDir/agent_state.json", $localJson)
        Write-Output ($rsp | ConvertTo-Json -Depth 6)
    }

    "tap-control" {
        $key = if ($Control) { $Control } else { $Arg1 }
        if (-not $key) { throw "Provide -Control <KEY> (e.g. MENU, START, R1, LSTICK)." }
        $dump = Invoke-AgentBroadcast -Dev $dev -CmdText "ui dump"
        if (-not $dump.ok) { throw "ui dump failed: $($dump.error)" }
        $ctrl = $dump.controls | Where-Object { $_.key -ieq $key } | Select-Object -First 1
        if (-not $ctrl) { throw "Control '$key' not found in ui dump." }
        if (-not $ctrl.visible) { throw "Control '$key' is currently hidden." }
        $x = [int][Math]::Round($ctrl.cx)
        $y = [int][Math]::Round($ctrl.cy)
        $dur = [Math]::Max(40, $DurationMs)
        $res = Invoke-AdbRaw @("-s", $dev, "shell", "input", "swipe", "$x", "$y", "$x", "$y", "$dur")
        if ($res.ExitCode -ne 0) { throw "adb input swipe failed: $($res.Text)" }
        Write-Output ([PSCustomObject]@{
            ok          = $true
            control     = $ctrl.key
            x           = $x
            y           = $y
            duration_ms = $dur
        } | ConvertTo-Json -Compress)
    }

    "screenshot" {
        $targetPath = if ($OutFile) { $OutFile } elseif ($Arg1) { $Arg1 } else { Join-Path $RepoRoot "out/screen.png" }
        $bytes = Save-VerifiedScreenshot -Dev $dev -Path $targetPath
        Write-Output ([PSCustomObject]@{ ok = $true; path = $targetPath; bytes = $bytes } | ConvertTo-Json -Compress)
    }

    "logcat" {
        $res = Invoke-AdbRaw @("-s", $dev, "logcat", "-d", "-t", "$Lines", "-s", "AC5Recomp:*", "AC5Agent:*", "SDL:*", "DEBUG:*", "vulkan:*")
        Write-Output $res.Text
    }

    "audit-ui" {
        $profiles = @(
            @{ name = "native";       cmd = "viewport reset" },
            @{ name = "phone_20_9";   cmd = "viewport 2400 1080 3.0" },
            @{ name = "phone_16_9";   cmd = "viewport 1920 1080 3.0" },
            @{ name = "foldable_4_3"; cmd = "viewport 2208 1840 2.75" }
        )
        $modes = @("game", "settings", "touch_editor")
        $results = @()
        $allPassed = $true

        if ($CaptureScreenshots) {
            New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
        }

        try {
            foreach ($prof in $profiles) {
                $vpRsp = Invoke-AgentBroadcast -Dev $dev -CmdText $prof.cmd
                if (-not $vpRsp.ok) {
                    $allPassed = $false
                    $results += [PSCustomObject]@{ profile = $prof.name; ok = $false; error = $vpRsp.error }
                    continue
                }
                foreach ($m in $modes) {
                    $mRsp = Invoke-AgentBroadcast -Dev $dev -CmdText "ui mode $m"
                    $dump = Invoke-AgentBroadcast -Dev $dev -CmdText "ui dump"
                    $ok = ($mRsp.ok -and $dump.ok -and $dump.validation.valid)
                    if (-not $ok) { $allPassed = $false }
                    $shotPath = $null
                    if ($CaptureScreenshots) {
                        $shotPath = Join-Path $OutDir "$($prof.name)_$m.png"
                        $null = Save-VerifiedScreenshot -Dev $dev -Path $shotPath
                    }
                    $results += [PSCustomObject]@{
                        profile             = $prof.name
                        mode                = $m
                        breakpoint          = $dump.viewport.breakpoint
                        dp                  = "$($dump.viewport.dp_w)x$($dump.viewport.dp_h)"
                        valid               = $dump.validation.valid
                        overlap_count       = $dump.validation.overlap_count
                        out_of_bounds_count = $dump.validation.out_of_bounds_count
                        overlaps            = $dump.validation.overlaps
                        oob                 = $dump.validation.oob
                        screenshot          = $shotPath
                    }
                }
            }
        } finally {
            $null = Invoke-AgentBroadcast -Dev $dev -CmdText "viewport reset"
            $null = Invoke-AgentBroadcast -Dev $dev -CmdText "ui mode game"
        }

        Write-Output ([PSCustomObject]@{
            ok     = $allPassed
            device = $dev
            checks = $results
        } | ConvertTo-Json -Depth 6)
        if (-not $allPassed) { exit 1 }
    }

    "bench" {
        $dur = [Math]::Max(1, $Seconds)
        $startCmd = if ($NoPhases) { "perf start nophases" } else { "perf start phases" }
        $sRsp = Invoke-AgentBroadcast -Dev $dev -CmdText $startCmd
        if (-not $sRsp.ok) {
            Write-Output ($sRsp | ConvertTo-Json -Depth 5)
            exit 1
        }
        Start-Sleep -Seconds $dur
        $stopRsp = Invoke-AgentBroadcast -Dev $dev -CmdText "perf stop"
        if (-not $stopRsp.ok) {
            $tmpJson = Join-Path $RepoRoot "out/agent_perf.json"
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $tmpJson) | Out-Null
            $pull = Invoke-AdbRaw @("-s", $dev, "pull", "$RemoteDir/agent_perf.json", $tmpJson)
            if ($pull.ExitCode -eq 0 -and (Test-Path $tmpJson)) {
                $stopRsp = (Get-Content $tmpJson -Raw | ConvertFrom-Json)
            }
        }
        if ($OutFile) {
            $dir = Split-Path -Parent $OutFile
            if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
            $jsonPretty = $stopRsp | ConvertTo-Json -Depth 8
            [System.IO.File]::WriteAllText($OutFile, $jsonPretty + "`n", [System.Text.UTF8Encoding]::new($false))
        }
        Write-Output ($stopRsp | ConvertTo-Json -Depth 8)
        if (-not $stopRsp.ok) { exit 1 }
    }
}
