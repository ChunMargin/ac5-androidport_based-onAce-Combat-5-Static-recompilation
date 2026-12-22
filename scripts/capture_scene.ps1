param(
    [int]$Frames = 180,
    [int]$ServerPort = 0,
    [string]$OutDir = "out\scenes"
)

$ErrorActionPreference = "Stop"

$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = Split-Path -Parent $ScriptRoot
$AdbHelper = Join-Path $ScriptRoot "ac5_adb.ps1"
$Pkg = "com.ac5recomp.android"
$RemoteDir = "/sdcard/Android/data/$Pkg/files"
$RemoteTmp = "$RemoteDir/capture_tmp.gscap"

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

function Invoke-Adb {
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

function Invoke-AgentCmd {
    param(
        [string]$Serial,
        [string]$Cmd
    )
    $argsList = @("-Device", $Serial, "cmd", $Cmd)
    if ($ServerPort -gt 0) {
        $argsList = @("-ServerPort", "$ServerPort") + $argsList
    }
    $raw = & $AdbHelper @argsList 2>&1 | ForEach-Object { "$_" }
    $joined = ($raw -join "`n").Trim()
    try {
        return ($joined | ConvertFrom-Json)
    } catch {
        return [PSCustomObject]@{ ok = $false; error = "invalid_json"; raw = $joined }
    }
}

function Get-ConnectedDevices {
    if ($ServerPort -gt 0) {
        $env:ANDROID_ADB_SERVER_PORT = "$ServerPort"
    }
    $res = Invoke-Adb @("devices")
    $list = @()
    foreach ($line in $res.Lines) {
        if ($line -match '^(\S+)\s+device$') {
            $serial = $Matches[1]
            $modelRes = Invoke-Adb @("-s", $serial, "shell", "getprop", "ro.product.model")
            $model = if ($modelRes.Text) { $modelRes.Text.Trim() } else { "Unknown Device" }
            $pidRes = Invoke-Adb @("-s", $serial, "shell", "pidof", $Pkg)
            $appPid = if ($pidRes.ExitCode -eq 0 -and $pidRes.Text) { $pidRes.Text.Trim() } else { "" }
            $list += [PSCustomObject]@{
                Serial = $serial
                Model  = $model
                Pid    = $appPid
            }
        }
    }
    return $list
}

function Sanitize-SceneName {
    param([string]$RawName)
    $name = $RawName.Trim()
    if (-not $name) {
        $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
        return "scene_$stamp.gscap"
    }
    $name = $name -replace '\s+', '_'
    $invalid = [System.IO.Path]::GetInvalidFileNameChars()
    foreach ($ch in $invalid) {
        $name = $name.Replace($ch, '_')
    }
    $name = $name.Trim('.', '_')
    if (-not $name) {
        $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
        return "scene_$stamp.gscap"
    }
    if (-not $name.ToLower().EndsWith(".gscap")) {
        $name = "$name.gscap"
    }
    return $name
}

function Show-ExistingScenes {
    param([string]$DirPath)
    if (-not (Test-Path $DirPath)) { return }
    $items = Get-ChildItem -Path $DirPath -Filter "*.gscap" | Sort-Object LastWriteTime -Descending
    if ($items.Count -eq 0) { return }
    Write-Host ""
    Write-Host "Saved scenes in ${DirPath}:" -ForegroundColor Cyan
    foreach ($it in $items) {
        $mb = [Math]::Round($it.Length / 1MB, 2)
        Write-Host ("  - {0,-36} {1,6:N2} MB  ({2})" -f $it.Name, $mb, $it.LastWriteTime.ToString("yyyy-MM-dd HH:mm"))
    }
}

$script:Adb = Get-AdbPath
if ($ServerPort -gt 0) {
    $env:ANDROID_ADB_SERVER_PORT = "$ServerPort"
}
$FullOutDir = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $RepoRoot $OutDir }

Write-Host "=====================================================" -ForegroundColor Green
Write-Host "  AC5 Android - GSCAP2 Scene Capture CLI ($Frames fields)" -ForegroundColor Green
Write-Host "  Output folder: $FullOutDir" -ForegroundColor DarkGray
Write-Host "=====================================================" -ForegroundColor Green

while ($true) {
    Write-Host ""
    Write-Host "Scanning connected ADB devices..." -ForegroundColor DarkGray
    $devices = Get-ConnectedDevices
    if ($devices.Count -eq 0) {
        Write-Host "No online ADB devices found." -ForegroundColor Yellow
        $ans = Read-Host "Press [R] to retry or [Q] to quit"
        if ($ans -match '^[qQ]') { break }
        continue
    }

    Write-Host ""
    Write-Host "Connected Android Devices:" -ForegroundColor Cyan
    for ($i = 0; $i -lt $devices.Count; $i++) {
        $d = $devices[$i]
        $state = if ($d.Pid) { "AC5 PID $($d.Pid)" } else { "AC5 not running" }
        Write-Host ("  [{0}] {1,-22} - {2} ({3})" -f ($i + 1), $d.Serial, $d.Model, $state)
    }
    Write-Host "  [R] Refresh devices"
    Write-Host "  [Q] Quit"
    Write-Host ""

    $choice = (Read-Host "Select device to start recording immediately").Trim()
    if ($choice -match '^[qQ]') { break }
    if ($choice -match '^[rR]' -or -not $choice) { continue }

    $idx = 0
    if (-not [int]::TryParse($choice, [ref]$idx) -or $idx -lt 1 -or $idx -gt $devices.Count) {
        Write-Host "Invalid selection: $choice" -ForegroundColor Yellow
        continue
    }

    $sel = $devices[$idx - 1]
    $st = Invoke-AgentCmd -Serial $sel.Serial -Cmd "status"
    if (-not $st.ok) {
        Write-Host "Cannot reach AC5 on $($sel.Serial) ($($sel.Model)): $($st.error)" -ForegroundColor Red
        Write-Host "Make sure Ace Combat 5 is open and in the target scene, then try again." -ForegroundColor DarkYellow
        continue
    }

    Write-Host ""
    Write-Host "Starting GSCAP2 capture on $($sel.Serial) ($($sel.Model)) for $Frames fields..." -ForegroundColor Green
    $startRsp = Invoke-AgentCmd -Serial $sel.Serial -Cmd "cap start $Frames capture_tmp.gscap"
    if (-not $startRsp.ok) {
        Write-Host "Failed to start capture: $($startRsp.error)" -ForegroundColor Red
        continue
    }

    $deadline = (Get-Date).AddSeconds(60)
    $lastStatus = $null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $cap = Invoke-AgentCmd -Serial $sel.Serial -Cmd "cap status"
        if (-not $cap.ok) { continue }
        $lastStatus = $cap
        $done = [int]$cap.fields_done
        $tgt = if ([int]$cap.fields_target -gt 0) { [int]$cap.fields_target } else { $Frames }
        $pct = [Math]::Min(100, [int][Math]::Round(($done * 100.0) / $tgt))
        $mb = [Math]::Round(([double]$cap.bytes) / 1MB, 2)
        Write-Host ("`rRecording... {0}/{1} fields ({2}%)  {3:N2} MB    " -f $done, $tgt, $pct, $mb) -NoNewline -ForegroundColor Cyan
        if (-not $cap.active -and -not $cap.pending) {
            break
        }
    }
    Write-Host ""

    if (-not $lastStatus -or ($lastStatus.fields_done -le 0 -and -not $lastStatus.finished)) {
        Write-Host "Capture did not finish cleanly. Check app status or try again." -ForegroundColor Red
        continue
    }

    $capMb = [Math]::Round(([double]$lastStatus.bytes) / 1MB, 2)
    Write-Host ("Capture complete: {0} fields, {1:N2} MB, truncated={2}" -f $lastStatus.fields_done, $capMb, $lastStatus.truncated) -ForegroundColor Green

    Write-Host ""
    $rawName = Read-Host "Enter name for .gscap file (e.g. stage1_low_alt_clouds)"
    $fileName = Sanitize-SceneName -RawName $rawName

    if (-not (Test-Path $FullOutDir)) {
        New-Item -ItemType Directory -Path $FullOutDir -Force | Out-Null
    }
    $localPath = Join-Path $FullOutDir $fileName
    if (Test-Path $localPath) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($fileName)
        $stamp = Get-Date -Format "HHmmss"
        $fileName = "${base}_${stamp}.gscap"
        $localPath = Join-Path $FullOutDir $fileName
        Write-Host "File already exists; saving as $fileName" -ForegroundColor Yellow
    }

    Write-Host "Pulling capture to $localPath ..." -ForegroundColor DarkGray
    $pull = Invoke-Adb @("-s", $sel.Serial, "pull", $RemoteTmp, $localPath)
    if ($pull.ExitCode -ne 0 -or -not (Test-Path $localPath) -or (Get-Item $localPath).Length -le 0) {
        Write-Host "Failed to pull capture file: $($pull.Text)" -ForegroundColor Red
        continue
    }

    $null = Invoke-Adb @("-s", $sel.Serial, "shell", "rm", "-f", $RemoteTmp)
    $finalMb = [Math]::Round((Get-Item $localPath).Length / 1MB, 2)
    Write-Host ("Saved: {0} ({1:N2} MB)" -f $localPath, $finalMb) -ForegroundColor Green
    Show-ExistingScenes -DirPath $FullOutDir

    Write-Host ""
    $again = (Read-Host "Record another scene? [Y/n]").Trim()
    if ($again -match '^[nN]') { break }
}

Write-Host "Done." -ForegroundColor DarkGray
