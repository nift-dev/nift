param([Parameter(Mandatory=$true)][string]$Nift)
$ErrorActionPreference = 'Continue'
$Nift = (Resolve-Path $Nift).Path
$root = Join-Path $env:RUNNER_TEMP ("nift-tasks-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
$helperDir = Join-Path $root 'helper dir'
New-Item -ItemType Directory -Path $helperDir | Out-Null
$helper = Join-Path $helperDir 'helper cmd.cmd'
@'
@echo off
setlocal EnableDelayedExpansion
set "a=%~1"
set "b=%~2"
set "c=%~3"
echo [!a!][!b!][!c!]
'@ | Set-Content -Path $helper -Encoding ascii

$tasks = [ordered]@{
  hello = 'echo hello'
  args = '"' + $helper + '"'
  pipe = 'echo alpha|findstr alpha'
  conditional = 'echo yes&&echo done'
  env = 'echo %NIFT_TASK_TEST%'
  where = 'cd'
  exit7 = 'cmd /D /S /C exit 7'
  stdin_task = 'findstr .'
  recurse_a = '"' + $Nift + '" run recurse_b'
  recurse_b = '"' + $Nift + '" run recurse_a'
  sleeper = 'ping -n 30 127.0.0.1 >nul'
}
$config = @{ tasks = $tasks } | ConvertTo-Json -Depth 5
$niftDir = Join-Path $root '.nift'
New-Item -ItemType Directory -Path $niftDir | Out-Null
Set-Content -Path (Join-Path $niftDir 'config.json') -Value $config -Encoding ascii

$failures = New-Object System.Collections.Generic.List[string]
function Check($name, $condition, $detail) {
  if ($condition) { Write-Host "ok   $name" }
  else { $failures.Add("$name : $detail"); Write-Host "FAIL $name : $detail" }
}
# Quote one argument using the Windows command-line rules the child C runtime
# parses (backslash-doubling before a quote, quotes doubled). PowerShell's
# native `&` invocation re-marshals arguments and silently strips embedded
# quotes, which made the quote-rejection case test nothing; build the command
# line ourselves and launch through .NET so nift receives exact boundaries.
function Quote-Arg([string]$a) {
  if ($a -eq '') { return '""' }
  if ($a -notmatch '[\s"]') { return $a }
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.Append('"')
  $bs = 0
  foreach ($ch in $a.ToCharArray()) {
    if ($ch -eq [char]92) { $bs++ }
    elseif ($ch -eq [char]34) { [void]$sb.Append([char]92, 2*$bs + 1); [void]$sb.Append('"'); $bs = 0 }
    else { if ($bs) { [void]$sb.Append([char]92, $bs); $bs = 0 }; [void]$sb.Append($ch) }
  }
  if ($bs) { [void]$sb.Append([char]92, 2*$bs) }
  [void]$sb.Append('"')
  return $sb.ToString()
}
function Invoke-Task([string[]]$taskArgs, [string]$stdin = $null) {
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $Nift
  $words = @()
  foreach ($a in $taskArgs) { $words += (Quote-Arg $a) }
  $psi.Arguments = ($words -join ' ')
  $psi.WorkingDirectory = $root
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $psi.RedirectStandardInput = ($null -ne $stdin)
  $p = New-Object System.Diagnostics.Process
  $p.StartInfo = $psi
  [void]$p.Start()
  if ($null -ne $stdin) { $p.StandardInput.Write($stdin + [Environment]::NewLine); $p.StandardInput.Close() }
  $outTask = $p.StandardOutput.ReadToEndAsync()
  $errTask = $p.StandardError.ReadToEndAsync()
  $p.WaitForExit()
  $out = $outTask.Result + $errTask.Result
  return @{ out = $out; code = $p.ExitCode }
}
function Out-Code($r) { return $r.out.Trim() }

$r = Invoke-Task @('run','hello'); Check 'ordinary command' ($r.code -eq 0 -and (Out-Code $r) -eq 'hello') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','args','a b','*c*',''); Check 'forwarded args quoted' ($r.code -eq 0 -and (Out-Code $r) -eq '[a b][*c*][]') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','args','a&b'); Check 'metacharacters stay literal' ($r.code -eq 0 -and (Out-Code $r) -eq '[a&b][][]') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','args','%PATH%'); Check 'percent argument refused' ($r.code -ne 0 -and $r.out -match 'unsafe') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','args','q"x'); Check 'quote argument refused' ($r.code -ne 0 -and $r.out -match 'unsafe') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','pipe'); Check 'pipeline command' ($r.code -eq 0 -and (Out-Code $r) -eq 'alpha') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','conditional'); Check 'conditional command' ($r.code -eq 0 -and (Out-Code $r) -eq "yes`r`ndone") "code=$($r.code) out=$($r.out)"
$env:NIFT_TASK_TEST = 'inherited'
$r = Invoke-Task @('run','env'); Check 'environment inherited' ($r.code -eq 0 -and (Out-Code $r) -eq 'inherited') "code=$($r.code) out=$($r.out)"
Remove-Item Env:NIFT_TASK_TEST
$r = Invoke-Task @('run','where'); Check 'project root working directory' ($r.code -eq 0 -and (Out-Code $r).ToLower() -eq $root.ToLower()) "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','exit7'); Check 'exit code propagates' ($r.code -eq 7) "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','stdin_task') 'hello'; Check 'interactive standard input' ($r.code -eq 0 -and (Out-Code $r) -eq 'hello') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','recurse_a'); Check 'recursive task detected' ($r.code -ne 0 -and $r.out -match 'recursive task invocation') "code=$($r.code) out=$($r.out)"
$r = Invoke-Task @('run','missing'); Check 'unknown task reported' ($r.code -ne 0 -and $r.out -match "unknown task 'missing'") "code=$($r.code) out=$($r.out)"

# Cancellation: kill the parent and verify the unique child command line is gone.
$marker = 'NIFT_CANCEL_' + [guid]::NewGuid().ToString('N')
$cancelTasks = [ordered]@{ sleeper = "set $marker=1& ping -n 30 127.0.0.1 >nul" }
Set-Content -Path (Join-Path $niftDir 'config.json') -Value (@{ tasks = $cancelTasks } | ConvertTo-Json -Depth 5) -Encoding ascii
$p = Start-Process -FilePath $Nift -ArgumentList @('run','sleeper') -WorkingDirectory $root -PassThru
Start-Sleep -Milliseconds 800
Stop-Process -Id $p.Id -Force
Start-Sleep -Milliseconds 500
$left = @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($marker) })
Check 'cancellation cleans child' ($left.Count -eq 0) "left=$($left.Count)"

Remove-Item -Recurse -Force $root
if ($failures.Count -ne 0) { $failures | ForEach-Object { Write-Host "FAIL $_" }; exit 1 }
Write-Host 'PASS Windows named task certification'
