# Runs the tests of one architecture, several at a time. Usage: .\tools\run_tests.ps1 <folder with the test programs>
param([Parameter(Mandatory)][string]$Bin)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$logs = Join-Path $Bin 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null
$groups = 'gamepad', 'saves', 'ai', 'basics', 'chat', 'data', 'install', 'depends', 'config', 'console', 'draw', 'enable', 'hang', 'input',
    'library', 'lua', 'lua-hang', 'lua-memory', 'lua-threads', 'mods', 'objects', 'reload', 'sounds', 'unload'
$waiting = @(@{ exe = 'editor_test'; group = '' }, @{ exe = 'hook_test'; group = '' }) + @($groups | ForEach-Object { @{ exe = 'script_test'; group = $_ } })
$waiting = [Collections.Queue]$waiting
$running = @()
$failed = @()
$passed = 0
while ($waiting.Count -or $running.Count) {
    while ($waiting.Count -and $running.Count -lt [Math]::Min(6, [Math]::Max(2, [Environment]::ProcessorCount))) {
        $t = $waiting.Dequeue()
        $t.log = Join-Path $logs "$($t.exe)$(if ($t.group) { '-' + $t.group }).txt"
        $more = @{}
        if ($t.group) { $more.ArgumentList = $t.group }
        $t.process = Start-Process (Join-Path $Bin "$($t.exe).exe") @more -WorkingDirectory $Bin -NoNewWindow -PassThru -RedirectStandardOutput $t.log -RedirectStandardError "$($t.log).err"
        $t.start = Get-Date
        $running += $t
    }
    Start-Sleep -Milliseconds 200
    $still = @()
    foreach ($t in $running) {
        $late = ((Get-Date) - $t.start).TotalSeconds -gt 180
        if (-not $t.process.HasExited -and -not $late) { $still += $t; continue }
        if (-not $t.process.HasExited) { $t.process.Kill() }
        $t.process.WaitForExit()
        $name = "$($t.exe) $($t.group)".Trim()
        if (-not $late -and (Select-String -Path $t.log -Pattern 'ALL PASSED' -Quiet)) { $passed++; continue }
        $failed += $name
        Write-Output "--- FAILED: $name$(if ($late) { ' (took too long)' })"
        Get-Content $t.log -Encoding UTF8 | Select-String 'FAIL' -Context 3, 0 | ForEach-Object { "$_" }
        Get-Content $t.log -Tail 5 -Encoding UTF8
    }
    $running = $still
}
Write-Output "$passed passed, $($failed.Count) failed"
if ($failed) { exit 1 }
