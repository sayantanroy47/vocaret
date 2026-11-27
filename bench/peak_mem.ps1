param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$ArgFile,
    [Parameter(Mandatory = $true)][string]$StdoutFile
)
# Runs the CLI with the argument line stored in ArgFile using System.Diagnostics.Process
# (Start-Process with redirection does not keep ExitCode). The process is polled every 20 ms
# and the largest PeakWorkingSet64 seen while it is alive is kept. stdout/stderr go to
# StdoutFile and StdoutFile.err. Output lines: PEAK_BYTES=<n>, EXIT=<code>.
$argLine = Get-Content -Raw -LiteralPath $ArgFile
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $Exe
$psi.Arguments = $argLine
$psi.UseShellExecute = $false
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.CreateNoWindow = $true
$p = [System.Diagnostics.Process]::Start($psi)
$outTask = $p.StandardOutput.ReadToEndAsync()
$errTask = $p.StandardError.ReadToEndAsync()
$peak = [int64]0
while (-not $p.HasExited) {
    try {
        $p.Refresh()
        $w = $p.PeakWorkingSet64
        if ($w -gt $peak) { $peak = $w }
    } catch {}
    Start-Sleep -Milliseconds 20
}
$p.WaitForExit()
$code = $p.ExitCode
try {
    $w = $p.PeakWorkingSet64
    if ($w -gt $peak) { $peak = $w }
} catch {}
[System.IO.File]::WriteAllText($StdoutFile, $outTask.Result)
[System.IO.File]::WriteAllText($StdoutFile + ".err", $errTask.Result)
Write-Output ("PEAK_BYTES=" + $peak)
Write-Output ("EXIT=" + $code)
