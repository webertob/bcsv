# A tour of the command-line tools of 1.6.1 on Windows, in PowerShell 5.1 or 7. Also a test: it stops with an
# error if a result is not as expected. CI runs it in both. (5.1 needs the byte order mark of this file.)
#
#   powershell -ExecutionPolicy Bypass -File demo_tools.ps1 [-Tools <directory with the .exe files>] [-Pause]

param([string]$Tools = (Join-Path $PSScriptRoot "bin"), [switch]$Pause)

$ErrorActionPreference = "Stop"
$env:PATH = (Resolve-Path $Tools).Path + [IO.Path]::PathSeparator + $env:PATH
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8   # how PowerShell reads what programs write
$work = Join-Path ([IO.Path]::GetTempPath()) "bcsv-demo-$PID"
New-Item -ItemType Directory $work | Out-Null
Push-Location $work

function Title($text) { Write-Host "`n=== $text" -ForegroundColor Cyan; if ($Pause) { Read-Host "Enter" | Out-Null } }

# Shows a command, runs it, and checks its exit code and, if given, that its output has a text.
function Run([string]$command, [string]$expect = "", [int]$code = 0) {
    Write-Host "PS> $command" -ForegroundColor Yellow
    $ErrorActionPreference = "Continue"                    # 5.1: text on standard error is no reason to stop
    $text = { if ($_ -is [Management.Automation.ErrorRecord]) { $_.Exception.Message } else { $_ } }   # of standard error
    $output = (Invoke-Expression "$command 2>&1" | ForEach-Object $text | Out-String -Width 200)
    $exit = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    Write-Host $output
    if ($exit -ne $code) { throw "exit code $exit instead of $code" }
    if ($expect -and -not $output.Contains($expect)) { throw "expected in the output: $expect" }
}

try {
    Title "PowerShell $($PSVersionTable.PSVersion), $(bcsvGrep --version | Select-Object -First 1)"

    Title "Two recordings, one of them with an umlaut in its name"
    $rows = 0..999 | ForEach-Object { "$_,$([string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.0}', 11 + $_ % 50 / 10)),$(if ($_ % 100 -eq 42) { 'FAULT' } else { 'OK' })" }
    [IO.File]::WriteAllLines("$work/run1.csv", @("time,voltage,status") + $rows)
    Run 'csv2bcsv --metadata operator=Anna --creation-time 0 run1.csv run1.bcsv'
    Run 'csv2bcsv --metadata operator=Jörg --creation-time 0 run1.csv "Prüfstand größe 2.bcsv"'
    Run 'bcsvHeader -m "Prüfstand größe 2.bcsv"' 'operator (string) = "Jörg"'

    Title "Search: rows by a text or a condition, files by their metadata"
    Run 'bcsvGrep FAULT run1.bcsv -m 3' '42: status="FAULT"'
    Run 'bcsvGrep --conditional "status == ''FAULT'' && voltage > 15" -r' 'voltage=15.2 status="FAULT"'
    Run 'bcsvGrep -c FAULT *.bcsv' 'run1.bcsv:10'
    Run 'bcsvGrep --meta --key operator -r' 'größe 2.bcsv:header: operator (string) = "Jörg"'
    Run 'bcsvGrep --where-meta operator=Anna --where-meta bcsv.col.* -r' '' 1
    Run 'bcsvGrep --where-meta operator=Anna -r' './run1.bcsv'
    Run 'bcsvGrep --jsonl --conditional "voltage > 15.8" run1.bcsv -m 2 | ForEach-Object { ($_ | ConvertFrom-Json).row }' '49'

    Title "Change metadata and rows"
    Run 'bcsvSed --footer-metadata checked=yes -i -r' 'footer replaced'
    Copy-Item run1.bcsv fixed.bcsv
    Run 'bcsvSed -c "status == ''FAULT''" -e "voltage = 0" -e "status = ''repaired''" -i fixed.bcsv' '20 cells changed'
    Run 'bcsvSed -e "time = ''x''" -i fixed.bcsv' 'cannot assign String' 1
    $recorder = [IO.File]::Open("$work/run1.bcsv", "Open", "ReadWrite", "ReadWrite")   # as if it was still recorded
    Run 'bcsvSed --metadata operator=Eve -i run1.bcsv' 'another program' 1
    $recorder.Dispose()

    Title "Show the difference, and make a patch of it"
    Run 'bcsvCompare --diff run1.bcsv fixed.bcsv --max-hunks 1' '+[42] time=42 voltage=0 status="repaired"' 1
    Run 'bcsvCompare --diff --format patch -o fix.bcsvpatch run1.bcsv fixed.bcsv' '' 1
    Run 'bcsvPatch "Prüfstand größe 2.bcsv" fix.bcsvpatch -n' 'the patch fits'
    Run 'bcsvPatch run1.bcsv fix.bcsvpatch -o patched.bcsv'
    Run 'bcsvCompare --diff fixed.bcsv patched.bcsv'

    Title "Merge the changes of two people"
    Run 'bcsvSed -d "time < 10" --creation-time 0 run1.bcsv -o shorter.bcsv' '10 rows deleted'
    Run 'bcsvMerge run1.bcsv fixed.bcsv shorter.bcsv -o merged.bcsv --json' '"clean":true'
    Run 'bcsvGrep -c repaired merged.bcsv' '10'
    Run 'bcsvSed -c "time == 42" -e "voltage = 99" run1.bcsv -o other.bcsv'
    Run 'bcsvMerge run1.bcsv fixed.bcsv other.bcsv -o no.bcsv' 'CONFLICT' 1

    Title "Pipes with BCSV data: in cmd, and in PowerShell 7.4 and later"
    Run 'cmd /c "type run1.bcsv | bcsvSampler -c ""status == ''FAULT''"" - | bcsv2csv - | find /c ""FAULT"""' '10'
    if ($PSVersionTable.PSVersion -ge [version]"7.4") {
        Run 'bcsvSampler -c "voltage > 15.8" run1.bcsv - | bcsvHead -n 2 -' '49,15.9,"OK"'
    } else {
        Write-Host "(This PowerShell changes bytes in pipes: here only text can be piped.)"
    }

    if (Get-Command git -ErrorAction SilentlyContinue) {
        Title "git: diff and merge of BCSV files"
        New-Item -ItemType Directory repo | Out-Null
        Set-Location repo
        Run 'git init -q -b main .'
        git config user.name demo; git config user.email demo@example.com; git config core.pager cat; git config core.autocrlf false
        git config diff.bcsv.command "bcsvCompare --git"
        git config merge.bcsv.driver "bcsvMerge --git %O %A %B %P"
        [IO.File]::WriteAllText("$work/repo/.gitattributes", "*.bcsv diff=bcsv merge=bcsv`n")
        Copy-Item ../run1.bcsv data.bcsv; git add -A; git commit -q -m base
        git checkout -q -b side; Copy-Item ../shorter.bcsv data.bcsv -Force; git commit -q -a -m shorter
        git checkout -q main; Copy-Item ../fixed.bcsv data.bcsv -Force
        Run 'git diff --stat'
        Run 'git diff | Select-String -SimpleMatch "[42]"' '+[42] time=42 voltage=0 status="repaired"'
        git commit -q -a -m fixed
        Run 'git merge --no-edit side' 'Auto-merging data.bcsv'
        Run 'bcsvCompare --diff data.bcsv ../merged.bcsv'
        Set-Location ..
    }
    Write-Host "`nAll as expected." -ForegroundColor Green
} finally {
    Pop-Location
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
