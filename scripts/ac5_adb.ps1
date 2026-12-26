# Copyright (c) 2026 Noe Marley Ginting
# SPDX-License-Identifier: Apache-2.0

param(
    [Parameter(Position = 0)]
    [ValidateSet("status", "cmd", "bench", "capture", "replay-bench", "pad", "screenshot", "logcat", "build-deploy", "help")]
    [string]$Action = "help",

    [Parameter(Position = 1)]
    [string]$Arg1 = "",

    [string]$Device = "",
    [string]$Command = "",
    [int]$Seconds = 10,
    [int]$Lines = 120,
    [int]$ServerPort = 0,
    [int]$Frames = 180,
    [int]$Loops = 3,
    [int]$Warmup = 1,
    [int]$Scale = 2,
    [string]$CapFile = "",
    [string]$PresentMode = "immediate",
    [string]$OutFile = "",
    [switch]$NoPhases,
    [switch]$NoPresent,
    [switch]$ProfilePasses,
    [switch]$Release,
    [switch]$PureRelease,
    [switch]$Stub,
    [switch]$Static,
    [switch]$Launch
)

$ErrorActionPreference = "Stop"

$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = Split-Path -Parent $ScriptRoot
$Pkg = "com.aeroee.android"
$Activity = "$Pkg/.AeroActivity"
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
  cmd "<cmd>"                    Send synchronous command (e.g. "preset 2", "fps on")
  bench [-Seconds 10] [-NoPhases] [-OutFile <path>]
                                 Run timed perf start/stop session and collect CPU/GPU/VRAM/RSS telemetry JSON
  capture [-Frames 180] [-OutFile <path>]
                                 Capture deterministic GSCAP2 DMA stream from live gameplay and pull to PC
  replay-bench [-CapFile <path>] [-Loops 3] [-Warmup 1] [-Scale 2] [-NoPresent] [-PresentMode immediate] [-OutFile <path>]
                                 Push/replay a static GSCAP2 capture deterministically with exact fidelity verification
  pad "<pad_cmd>"                Inject DualShock 2 pad command (e.g. "press start 150", "stick left 0.5 0 400")
  screenshot [-OutFile <path>]   Capture verified PNG screenshot via adb exec-out screencap
  logcat [-Lines 120]            Non-blocking logcat dump filtered for AC5Recomp/AC5Agent/SDL/vulkan
  build-deploy [-Release] [-PureRelease] [-Launch] [-Stub]
                                 Auto-set JAVA_HOME, build APK (-Release=benchmark, -PureRelease=release), install via adb, and launch/verify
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
        $stState = ($st.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
        if ($st.ExitCode -eq 0 -and $stState -and $stState.Trim() -eq "device") {
            return $target
        }
        if ($target -match ":\d+$") {
            $null = Invoke-AdbRaw @("connect", $target)
            $st2 = Invoke-AdbRaw @("-s", $target, "get-state")
            $st2State = ($st2.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
            if ($st2.ExitCode -eq 0 -and $st2State -and $st2State.Trim() -eq "device") {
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
            $stState = ($st.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
            if ($st.ExitCode -eq 0 -and $stState -and $stState.Trim() -eq "device") {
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
            $stState = ($st.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
            if ($st.ExitCode -eq 0 -and $stState -and $stState.Trim() -eq "device") {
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
    $gradleTask = if ($PureRelease) { "assembleRelease" } elseif ($Release) { "assembleBenchmark" } else { "assembleDebug" }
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

    $apkRel = if ($PureRelease) {
        "android\app\build\outputs\apk\release\app-release.apk"
    } elseif ($Release) {
        "android\app\build\outputs\apk\benchmark\app-benchmark.apk"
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
        if ($PureRelease) {
            Write-Host '{"ok":true,"installed":true,"launched":true,"variant":"release","agent":false}'
            exit 0
        }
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

    "screenshot" {
        $targetPath = if ($OutFile) { $OutFile } elseif ($Arg1) { $Arg1 } else { Join-Path $RepoRoot "out/screen.png" }
        $bytes = Save-VerifiedScreenshot -Dev $dev -Path $targetPath
        Write-Output ([PSCustomObject]@{ ok = $true; path = $targetPath; bytes = $bytes } | ConvertTo-Json -Compress)
    }

    "logcat" {
        $res = Invoke-AdbRaw @("-s", $dev, "logcat", "-d", "-t", "$Lines", "-s", "AC5Recomp:*", "AC5Agent:*", "SDL:*", "DEBUG:*", "vulkan:*")
        Write-Output $res.Text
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

    "capture" {
        $fCount = [Math]::Max(1, [Math]::Min(1800, $Frames))
        $localOut = if ($OutFile) { $OutFile } elseif ($Arg1) { $Arg1 } else { Join-Path $RepoRoot "out/bench_stage1.gscap" }
        $remoteName = Split-Path -Leaf $localOut
        if (-not $remoteName -or $remoteName -notmatch '\.gscap$') {
            $remoteName = "bench_stage1.gscap"
        }
        $remotePath = "$RemoteDir/$remoteName"
        Write-Host "Starting deterministic GSCAP2 DMA capture on $dev ($fCount fields -> $remoteName)..."
        $sRsp = Invoke-AgentBroadcast -Dev $dev -CmdText "cap start $fCount $remoteName"
        if (-not $sRsp.ok) {
            Write-Output ($sRsp | ConvertTo-Json -Depth 5)
            exit 1
        }
        $done = $null
        for ($i = 0; $i -lt 90; $i++) {
            Start-Sleep -Seconds 1
            $st = Invoke-AgentBroadcast -Dev $dev -CmdText "cap status"
            if (-not $st.ok) {
                Write-Warning "cap status error: $($st.error)"
                continue
            }
            $mb = [Math]::Round(($st.bytes / 1048576.0), 2)
            Write-Host "  [$($i + 1)s] fields=$($st.fields_done)/$($st.fields_target) bytes=${mb}MB active=$($st.active) pending=$($st.pending) finished=$($st.finished) gfxq=$($st.gfxq_on)"
            if ($st.finished -and -not $st.active) {
                $done = $st
                break
            }
        }
        if (-not $done) {
            throw "Capture timed out waiting to finish on $dev."
        }
        $outDir = Split-Path -Parent $localOut
        if ($outDir) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
        Write-Host "Pulling $remotePath -> $localOut..."
        $pull = Invoke-AdbRaw @("-s", $dev, "pull", $remotePath, $localOut)
        if ($pull.ExitCode -ne 0 -or -not (Test-Path $localOut)) {
            throw "Failed pulling capture from ${remotePath}: $($pull.Text)"
        }
        $sz = (Get-Item $localOut).Length
        if ($sz -lt 4096) {
            throw "Pulled capture $localOut is unexpectedly small ($sz bytes)."
        }
        $mbFinal = [Math]::Round(($sz / 1048576.0), 2)
        Write-Output ([PSCustomObject]@{
            ok        = $true
            device    = $dev
            path      = $localOut
            bytes     = $sz
            size_mb   = $mbFinal
            fields    = $done.fields_done
            truncated = $done.truncated
        } | ConvertTo-Json -Compress)
    }

    "replay-bench" {
        $localCap = if ($CapFile) { $CapFile } elseif ($Arg1) { $Arg1 } else { Join-Path $RepoRoot "out/bench_stage1.gscap" }
        if (-not (Test-Path $localCap)) {
            throw "Capture file not found: $localCap"
        }
        $localCapInfo = Get-Item $localCap
        $capName = Split-Path -Leaf $localCap
        $remoteCapName = ($capName -replace '[^A-Za-z0-9._-]', '_')
        $remoteCap = "$RemoteDir/$remoteCapName"
        $remoteRes = "$RemoteDir/replay_bench_result.json"
        $remoteProf = "$RemoteDir/replay_pass_profile.txt"
        $safeDev = ($dev -replace '[^A-Za-z0-9_-]', '_')
        $localOut = if ($OutFile) { $OutFile } else { Join-Path $RepoRoot "out/replay_bench_${safeDev}.json" }
        $localProf = Join-Path $RepoRoot "out/replay_pass_profile_${safeDev}.txt"

        $remoteSzRes = Invoke-AdbRaw @("-s", $dev, "shell", "stat -c %s '$remoteCap' 2>/dev/null || echo -1")
        $remoteSzStr = ($remoteSzRes.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
        $remoteSz = -1L
        if ($remoteSzStr -and [long]::TryParse($remoteSzStr.Trim(), [ref]$remoteSz) -and $remoteSz -eq $localCapInfo.Length) {
            Write-Host "Remote capture already up-to-date on $dev ($remoteCap, $remoteSz bytes)."
        } else {
            Write-Host "Pushing $localCap ($($localCapInfo.Length) bytes) -> $dev`:$remoteCap..."
            $null = Invoke-AdbRaw @("-s", $dev, "shell", "mkdir -p '$RemoteDir'")
            $push = Invoke-AdbRaw @("-s", $dev, "push", $localCap, $remoteCap)
            if ($push.ExitCode -ne 0) {
                throw "Failed pushing capture to ${dev}: $($push.Text)"
            }
        }

        $null = Invoke-AdbRaw @("-s", $dev, "shell", "rm -f '$remoteRes' '$remoteProf'")
        $null = Invoke-AdbRaw @("-s", $dev, "shell", "input keyevent KEYCODE_WAKEUP")
        $null = Invoke-AdbRaw @("-s", $dev, "shell", "am force-stop $Pkg")

        $npVal = if ($NoPresent) { "1" } else { "0" }
        $startArgs = @(
            "-s", $dev, "shell", "am", "start", "-n", $Activity,
            "--es", "PS2_REPLAY_BENCH", $remoteCap,
            "--es", "PS2_REPLAY_WARMUP", "$Warmup",
            "--es", "PS2_REPLAY_LOOPS", "$Loops",
            "--es", "PS2_UPSCALE", "$Scale",
            "--es", "PS2_REPLAY_NOPRESENT", $npVal,
            "--es", "PS2_PRESENT_MODE", $PresentMode,
            "--es", "PS2_REPLAY_OUT", $remoteRes
        )
        if ($PSBoundParameters.ContainsKey("Frames")) {
            $startArgs += @("--es", "PS2_REPLAY_FIELDS", "$Frames")
        }
        if ($ProfilePasses) {
            $startArgs += @("--es", "PS2_REPLAY_PROFILE_PASSES", "1")
        }

        Write-Host "Launching deterministic replay-bench on $dev (warmup=$Warmup loops=$Loops scale=${Scale}x nopresent=$npVal present=$PresentMode)..."
        $stRes = Invoke-AdbRaw $startArgs
        if ($stRes.ExitCode -ne 0) {
            throw "am start failed: $($stRes.Text)"
        }

        $gotJson = $false
        $deadTicks = 0
        for ($i = 0; $i -lt 180; $i++) {
            Start-Sleep -Seconds 1
            $chk = Invoke-AdbRaw @("-s", $dev, "shell", "test -f '$remoteRes' && echo READY || echo WAIT")
            $chkState = ($chk.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
            if ($chkState -and $chkState.Trim() -eq "READY") {
                $gotJson = $true
                break
            }
            $pidChk = Invoke-AdbRaw @("-s", $dev, "shell", "pidof $Pkg")
            $pidVal = ($pidChk.Lines | Where-Object { $_ -and $_ -notmatch "^\*" } | Select-Object -Last 1)
            if (-not $pidVal) {
                $deadTicks++
                if ($deadTicks -ge 3) {
                    $tailLog = Invoke-AdbRaw @("-s", $dev, "logcat", "-d", "-t", "60", "-s", "AC5Recomp:*", "AC5Agent:*", "DEBUG:*", "vulkan:*")
                    Write-Host $tailLog.Text
                    throw "App exited before writing $remoteRes on $dev."
                }
            } else {
                $deadTicks = 0
            }
        }
        if (-not $gotJson) {
            throw "Timed out waiting for $remoteRes on $dev."
        }

        $outDir = Split-Path -Parent $localOut
        if ($outDir) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
        $pull = Invoke-AdbRaw @("-s", $dev, "pull", $remoteRes, $localOut)
        if ($pull.ExitCode -ne 0 -or -not (Test-Path $localOut)) {
            throw "Failed pulling result JSON: $($pull.Text)"
        }
        $data = Get-Content $localOut -Raw | ConvertFrom-Json
        if (-not $data.ok) {
            Write-Output ($data | ConvertTo-Json -Depth 6)
            exit 1
        }
        $s = $data.summary
        Write-Host ""
        Write-Host "=== Replay Bench Report [$dev] ==="
        Write-Host ("GPU: {0} | Scale: {1}x | Swap: {2}x{3} | Fidelity: exact_match={4} (mismatch={5})" -f $s.gpu, $s.rt_scale, $s.swap_w, $s.swap_h, $data.fidelity.exact_match, $data.fidelity.total_mismatch_fields)
        Write-Host ("Capture: {0} ({1} fields, {2} MB, level={3})" -f $capName, $data.capture.fields, $data.capture.stream_mb, $data.capture.level)
        Write-Host "Passes:"
        foreach ($p in $data.passes) {
            Write-Host ("  Pass {0}: fields={1} mismatch={2} gpu_samples={3} | gpu={4:N3}ms (scene={5:N3} up={6:N3}) rec={7:N3}ms wall={8:N3}ms/f | draws={9} mesh={10} rp={11} snap={12} rt_sw={13}" -f $p.pass, $p.fields, $p.mismatch_fields, $p.gpu_samples, $p.gpu_total_ms, $p.gpu_scene_ms, $p.gpu_upscale_ms, $p.host_record_ms, $p.wall_ms_per_field, $p.draws, $p.mesh_draws, $p.rp_begins, $p.snap_copies, $p.rt_switches)
        }
        Write-Host "Summary (mean +- stddev, CV%):"
        Write-Host ("  gpu_scene_ms      : {0:N3} +- {1:N3} ms (CV {2:N2}%)" -f $s.gpu_scene_ms.mean, $s.gpu_scene_ms.stddev, $s.gpu_scene_ms.cv_pct)
        Write-Host ("  gpu_upscale_ms    : {0:N3} +- {1:N3} ms (CV {2:N2}%)" -f $s.gpu_upscale_ms.mean, $s.gpu_upscale_ms.stddev, $s.gpu_upscale_ms.cv_pct)
        Write-Host ("  gpu_total_ms      : {0:N3} +- {1:N3} ms (CV {2:N2}%)" -f $s.gpu_total_ms.mean, $s.gpu_total_ms.stddev, $s.gpu_total_ms.cv_pct)
        Write-Host ("  host_record_ms    : {0:N3} +- {1:N3} ms (CV {2:N2}%)" -f $s.host_record_ms.mean, $s.host_record_ms.stddev, $s.host_record_ms.cv_pct)
        Write-Host ("  wall_ms_per_field : {0:N3} +- {1:N3} ms (CV {2:N2}%)" -f $s.wall_ms_per_field.mean, $s.wall_ms_per_field.stddev, $s.wall_ms_per_field.cv_pct)
        Write-Host ("  effective_fps     : {0:N2} | gpu_fps: {1:N2}" -f $s.effective_fps.mean, $s.gpu_fps.mean)
        Write-Host ("Counters: draws/f={0:N1} mesh={1} rp={2} snap={3} date_snaps={4} rt_sw={5} colclips={6} tex={7} ({8:N2}MB) rss={9:N1}MB" -f $s.draws_per_frame, $s.mesh_draws, $s.rp_begins, $s.snap_copies, $s.date_snaps, $s.rt_switches, $s.colclips, $s.tex_count, $s.tex_mb, $s.rss_mb)
        Write-Host "Saved JSON: $localOut"
        if ($ProfilePasses) {
            $profPull = Invoke-AdbRaw @("-s", $dev, "pull", $remoteProf, $localProf)
            if ($profPull.ExitCode -eq 0 -and (Test-Path $localProf)) {
                Write-Host "Saved Pass Profile: $localProf"
            } else {
                Write-Warning "Pass profile not found at $remoteProf"
            }
        }
    }
}
