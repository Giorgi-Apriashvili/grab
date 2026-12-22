#Requires -Version 7
# Runs grab_tests.exe as parallel shards: the doctest cases are taken in file order (doctest's own
# default, as in a serial run or CI), split into contiguous ranges (--first/--last, balanced by the durations of the
# last run when there are some) and run all at once, each shard in its own process with a fresh
# APPDATA, LOCALAPPDATA, TEMP and TMP of its own and no GRAB_CONFIG. Then the cases of the doctest
# suite "serial" (those that can't share the machine; each says why) run alone. Every case runs
# exactly once: the run fails when a shard fails a case, crashes, hangs past -Timeout (it is
# killed with every process it started), exits with an error, or runs other cases than its range
# holds. Prints one line per shard, a total line and the failing cases' output; keeps each case's
# time next to the exe (grab_tests.durations.tsv) for the next run's balance.
#
#   pwsh -File tests/run_shards.ps1                         # build\clang-cl-debug's grab_tests.exe
#   pwsh -File tests/run_shards.ps1 -Exe build\msvc-release\tests\grab_tests.exe -Shards 12
#   pwsh -File tests/run_shards.ps1 '-tc=*proxy*' '-sfe=*test_jump*'   # doctest filters, passed on
#
# Quote a filter with a comma in it ('-tc=a*,b*'): PowerShell splits it otherwise. The test suite
# filters (-ts, -tse) are the runner's own. CI runs the suite whole (ctest); this is for local runs.
# Exit code: 0 every case passed and the counts match; 1 a failure; 2 the run couldn't start.
[CmdletBinding(PositionalBinding = $false)]
param(
    # The grab_tests.exe to run. Default: build\clang-cl-debug\tests\grab_tests.exe of this repo.
    [string]$Exe,
    # Processes at once (fewer when fewer cases). Measured here (32 logical CPUs, debug build): 4 shards
    # 125 s, 8 65 s, 12 44 s, 16 35 s, the slowest case alone 28 s; serially 479 s.
    [ValidateRange(1, 64)][int]$Shards = 16,
    # Minutes a shard may take before it is killed. Default: 5 with 4 shards or more (a shard takes
    # under a minute; agents' commands are cut off at 10, and the runner should name the hung case
    # first), else 15 (a whole serial run takes about 8).
    [ValidateRange(0.05, 600)][double]$Timeout = 15,
    # Folder for the shards' homes and output, kept afterwards. Default: a new folder in the temp
    # folder, removed when everything passed.
    [string]$Work,
    # Keep the default folder even when everything passed.
    [switch]$Keep,
    # doctest filters for a focused run (-tc=, -tce=, -sf=, -sfe=, -sc=, -sce=, ...).
    [Parameter(ValueFromRemainingArguments)][string[]]$Doctest
)
$ErrorActionPreference = 'Stop'
if (-not $PSBoundParameters.ContainsKey('Timeout') -and $Shards -ge 4) { $Timeout = 5 }
$clock = [Diagnostics.Stopwatch]::StartNew()
$serialSuite = 'serial'

function Stop-Run([string]$message) {
    Write-Host "shards: $message"
    exit 2
}

# ---- what to run ----------------------------------------------------------------------------------

if (-not $Exe) { $Exe = Join-Path $PSScriptRoot '..\build\clang-cl-debug\tests\grab_tests.exe' }
if (-not (Test-Path -LiteralPath $Exe -PathType Leaf)) { Stop-Run "no test program at $Exe (build it first, or pass -Exe)" }
$Exe = (Resolve-Path -LiteralPath $Exe).ProviderPath

$userArgs = [Collections.Generic.List[string]]::new()
foreach ($a in @($Doctest)) {
    if ($null -eq $a) { continue }
    # pwsh -File reads '-tc=ssh: a*' as the parameter "-tc=ssh" and the value " a*" (its -name:value
    # form): a doctest option takes no separate value, so such a piece goes back with its colon.
    if ($userArgs.Count -and -not $a.StartsWith('-')) { $userArgs[$userArgs.Count - 1] += ":$a" }
    else { $userArgs.Add($a) }
}
# The doctest filters and options the runner passes on.
$passedOn = '^-+(dt-)?(test-case|tc|test-case-exclude|tce|source-file|sf|source-file-exclude|sfe|subcase|sc|' +
'subcase-exclude|sce|subcase-filter-levels|scfl|success|s|case-sensitive|cs|no-throw|nt|no-breaks|nb|' +
'no-skip|ns|no-path-filenames|npf|no-line-numbers|nln|gnu-file-line|gfl|no-debug-output|ndo|no-intro|ni|' +
'no-version|nv|no-skipped-summary|nss)(=|$)'
# Options the runner sets itself, or that would hide what it reads (the duration lines, the summary).
$taken = '^-+(dt-)?(first|f|last|l|order-by|ob|rand-seed|rs|duration|d|count|c|list-test-cases|ltc|' +
'list-test-suites|lts|list-reporters|lr|reporters|r|out|o|minimal|m|quiet|q|no-exitcode|ne|no-run|nr|' +
'exit|e|help|h|\?|version|v|no-colors|nc|force-colors|fc|abort-after|aa|test-suite|ts|' +
'test-suite-exclude|tse)(=|$)'
foreach ($a in $userArgs) {
    if ($a -match $taken) { Stop-Run "'$a': the runner sets that itself (or it would hide a shard's results); filter with -tc, -tce, -sf, -sfe, -sc, -sce" }
    if ($a -notmatch '^-') { Stop-Run "'$a' is not a doctest option (they start with - or --)" }
    # doctest ignores an option it doesn't know: a focused run would quietly become a whole one.
    if ($a -notmatch $passedOn) { Stop-Run "'$a' is not a doctest filter or option the runner passes on (-tc=, -tce=, -sf=, -sfe=, -sc=, -sce=, -scfl=, -s, -cs, -nt, -nb, -ns, -npf, -nln, -gfl, -ndo, -ni, -nv, -nss)" }
}
# pwsh -File reads an argument such as '-tc=a:' as a parameter name with a colon, and its value
# from the next argument (or drops it when none comes). Compare with what pwsh was given: each
# raw argument after the script that starts with - and isn't the runner's own must arrive whole.
$raw = [Environment]::GetCommandLineArgs()
$self = -1
for ($i = 0; $i -lt $raw.Count; $i++) {
    try { if ([IO.Path]::GetFullPath($raw[$i]) -ieq $PSCommandPath) { $self = $i; break } } catch { }
}
if ($self -ge 0) {
    $own = @($MyInvocation.MyCommand.Parameters.Keys)
    for ($i = $self + 1; $i -lt $raw.Count; $i++) {
        $a = $raw[$i]
        if ($a -notmatch '^-' -or $a -eq '--') { continue }
        $name = ($a -replace '^-+', '') -replace ':.*$', ''
        if ($name -and @($own | Where-Object { $_.StartsWith($name, [StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
        if (-not $userArgs.Contains($a)) { Stop-Run "'$a' reached the runner changed (pwsh -File reads '-x:' as a parameter taking the next argument, and a word after a filter is joined to it); pass a filter as -Doctest:'$a'" }
    }
}
# The live cases log in to real servers when these are set: several shards at once would go over a
# server's logins (Main's sshd and fail2ban allow only a few). Run those whole, one process.
$live = @(Get-ChildItem Env: | Where-Object Name -like 'GRAB_TEST_*' | ForEach-Object Name)
if ($live.Count -gt 0) {
    Stop-Run "$($live -join ', ') set: live cases log in to real servers and must not run in several processes at once; run grab_tests.exe itself for them"
}

if ($Work) {
    $keepWork = $true
} else {
    $Work = Join-Path ([IO.Path]::GetTempPath()) ("grab-shards-{0:yyyyMMdd-HHmmss}-{1}" -f (Get-Date), $PID)
    $keepWork = [bool]$Keep
}
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Work = (Resolve-Path -LiteralPath $Work).ProviderPath
$durationsFile = Join-Path (Split-Path -Parent $Exe) 'grab_tests.durations.tsv'

# ---- processes ------------------------------------------------------------------------------------

# A child started suspended in a job object of its own (so a timeout or the end of the run kills
# everything it started), stdin NUL, stdout and stderr to files, the environment given, then let go.
if (-not ('GrabShards.Child' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

namespace GrabShards {
public sealed class Child : IDisposable {
    [StructLayout(LayoutKind.Sequential)]
    struct STARTUPINFO {
        public int cb;
        public IntPtr lpReserved, lpDesktop, lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2;
        public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
    [StructLayout(LayoutKind.Sequential)]
    struct SECURITY_ATTRIBUTES { public int nLength; public IntPtr lpSecurityDescriptor; public int bInheritHandle; }
    [StructLayout(LayoutKind.Sequential)]
    struct BASIC_LIMIT {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct IO_COUNTERS { public ulong Reads, Writes, Others, ReadBytes, WriteBytes, OtherBytes; }
    [StructLayout(LayoutKind.Sequential)]
    struct EXTENDED_LIMIT {
        public BASIC_LIMIT Basic;
        public IO_COUNTERS Io;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct ACCOUNTING {
        public long TotalUserTime, TotalKernelTime, ThisPeriodTotalUserTime, ThisPeriodTotalKernelTime;
        public uint TotalPageFaultCount, TotalProcesses, ActiveProcesses, TotalTerminatedProcesses;
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags,
                                      IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, ref SECURITY_ATTRIBUTES sa, uint disposition,
                                     uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateJobObjectW(IntPtr sa, string name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(IntPtr job, int cls, ref EXTENDED_LIMIT info, int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool QueryInformationJobObject(IntPtr job, int cls, out ACCOUNTING info, int size, IntPtr ret);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool QueryInformationJobObject(IntPtr job, int cls, out EXTENDED_LIMIT info, int size, IntPtr ret);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool TerminateJobObject(IntPtr job, uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern uint WaitForSingleObject(IntPtr handle, uint ms);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CloseHandle(IntPtr handle);

    IntPtr process_ = IntPtr.Zero, job_ = IntPtr.Zero;
    public int Id { get; private set; }

    // One argument as the C runtime reads it back (CommandLineToArgvW's rules).
    public static string Quote(string a) {
        if (a.Length > 0 && a.IndexOfAny(new[] { ' ', '\t', '\n', '\v', '"' }) < 0) return a;
        var s = new StringBuilder("\"");
        for (int i = 0; ; ++i) {
            int slashes = 0;
            while (i < a.Length && a[i] == '\\') { ++i; ++slashes; }
            if (i == a.Length) { s.Append('\\', slashes * 2); break; }
            if (a[i] == '"') s.Append('\\', slashes * 2 + 1).Append('"');
            else s.Append('\\', slashes).Append(a[i]);
        }
        return s.Append('"').ToString();
    }

    static IntPtr Open(string name, uint access, uint disposition, ref SECURITY_ATTRIBUTES sa) {
        IntPtr h = CreateFileW(name, access, 7 /* read, write, delete */, ref sa, disposition, 0x80, IntPtr.Zero);
        if (h == new IntPtr(-1)) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot open " + name);
        return h;
    }

    public static Child Start(string exe, string[] args, string dir, IDictionary<string, string> env,
                              string stdout, string stderr) {
        var child = new Child();
        var sa = new SECURITY_ATTRIBUTES { nLength = Marshal.SizeOf<SECURITY_ATTRIBUTES>(), bInheritHandle = 1 };
        IntPtr input = IntPtr.Zero, output = IntPtr.Zero, error = IntPtr.Zero, block = IntPtr.Zero;
        try {
            input = Open("NUL", 0x80000000 /* GENERIC_READ */, 3 /* OPEN_EXISTING */, ref sa);
            output = Open(stdout, 0x40000000 /* GENERIC_WRITE */, 2 /* CREATE_ALWAYS */, ref sa);
            error = Open(stderr, 0x40000000, 2, ref sa);
            child.job_ = CreateJobObjectW(IntPtr.Zero, null);
            if (child.job_ == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot make a job object");
            var limits = new EXTENDED_LIMIT();
            // Closing the job kills what is left in it; a program that asks to leave it may (as
            // outside a job: grab's own start_independent).
            limits.Basic.LimitFlags = 0x2000 /* KILL_ON_JOB_CLOSE */ | 0x800 /* BREAKAWAY_OK */;
            if (!SetInformationJobObject(child.job_, 9, ref limits, Marshal.SizeOf<EXTENDED_LIMIT>()))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot set up the job object");
            var names = new List<string>(env.Keys);
            names.Sort(StringComparer.OrdinalIgnoreCase);
            var text = new StringBuilder();
            foreach (var n in names) text.Append(n).Append('=').Append(env[n]).Append('\0');
            text.Append('\0');
            block = Marshal.StringToHGlobalUni(text.ToString());
            var si = new STARTUPINFO { cb = Marshal.SizeOf<STARTUPINFO>(), dwFlags = 0x100 /* STARTF_USESTDHANDLES */,
                                       hStdInput = input, hStdOutput = output, hStdError = error };
            var cmd = new StringBuilder(Quote(exe));
            foreach (var a in args) cmd.Append(' ').Append(Quote(a));
            PROCESS_INFORMATION pi;
            if (!CreateProcessW(exe, cmd, IntPtr.Zero, IntPtr.Zero, true, 0x4 /* SUSPENDED */ | 0x400 /* UNICODE_ENVIRONMENT */,
                                block, dir, ref si, out pi))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot start " + exe);
            child.process_ = pi.hProcess;
            child.Id = pi.dwProcessId;
            if (!AssignProcessToJobObject(child.job_, pi.hProcess)) {
                int e = Marshal.GetLastWin32Error();
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hThread);
                throw new Win32Exception(e, "cannot put the shard in its job object");
            }
            bool resumed = ResumeThread(pi.hThread) != 0xFFFFFFFF;
            int resumeError = Marshal.GetLastWin32Error();
            CloseHandle(pi.hThread);
            if (!resumed) throw new Win32Exception(resumeError, "cannot start the shard's thread");
            return child;
        } catch {
            child.Dispose();
            throw;
        } finally {
            if (input != IntPtr.Zero) CloseHandle(input);
            if (output != IntPtr.Zero) CloseHandle(output);
            if (error != IntPtr.Zero) CloseHandle(error);
            if (block != IntPtr.Zero) Marshal.FreeHGlobal(block);
        }
    }

    public bool WaitExit(int ms) { return WaitForSingleObject(process_, (uint)ms) == 0; }
    public int ExitCode { get { uint c; return GetExitCodeProcess(process_, out c) ? unchecked((int)c) : -1; } }
    // Processes still in the job (the shard's own and whatever it started that hasn't ended).
    public int Active { get { ACCOUNTING a; return QueryInformationJobObject(job_, 1, out a, Marshal.SizeOf<ACCOUNTING>(), IntPtr.Zero) ? (int)a.ActiveProcesses : -1; } }
    public double PeakMiB { get { EXTENDED_LIMIT e; return QueryInformationJobObject(job_, 9, out e, Marshal.SizeOf<EXTENDED_LIMIT>(), IntPtr.Zero) ? e.PeakJobMemoryUsed.ToUInt64() / 1048576.0 : -1; } }
    public void KillAll(uint code) { if (job_ != IntPtr.Zero) TerminateJobObject(job_, code); }
    public void Dispose() {
        if (process_ != IntPtr.Zero) { CloseHandle(process_); process_ = IntPtr.Zero; }
        if (job_ != IntPtr.Zero) { CloseHandle(job_); job_ = IntPtr.Zero; } // kills what is left
    }

    // Contiguous ranges of weights in k parts at most, the heaviest part as light as it can be:
    // the start index of each part.
    public static int[] Split(double[] w, int k) {
        double lo = 0, hi = 0;
        foreach (var x in w) { lo = Math.Max(lo, x); hi += x; }
        for (int round = 0; round < 100 && hi - lo > 1e-6; ++round) {
            double mid = (lo + hi) / 2;
            if (Parts(w, mid, null) <= k) hi = mid; else lo = mid;
        }
        var starts = new List<int>();
        Parts(w, hi, starts);
        return starts.ToArray();
    }
    static int Parts(double[] w, double cap, List<int> starts) {
        int parts = 0;
        double sum = 0;
        for (int i = 0; i < w.Length; ++i) {
            if (parts == 0 || sum + w[i] > cap) {
                ++parts;
                sum = 0;
                if (starts != null) starts.Add(i);
            }
            sum += w[i];
        }
        return parts;
    }
}
}
'@
}

# The environment for one process: the caller's, with a fresh home and temp folder of its own and
# no GRAB_CONFIG (test_main.cpp points APPDATA, LOCALAPPDATA and the user's home further in, per
# process; TEMP is what keeps the cases' fixed scratch names apart).
function New-Home([string]$dir) {
    # Fresh also in a -Work folder an earlier run used.
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
    foreach ($sub in 'Roaming', 'Local', 'TEMP~1') { New-Item -ItemType Directory -Force -Path (Join-Path $dir $sub) | Out-Null }
    $vars = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($e in [Environment]::GetEnvironmentVariables().GetEnumerator()) { $vars[[string]$e.Key] = [string]$e.Value }
    $vars['APPDATA'] = Join-Path $dir 'Roaming'
    $vars['LOCALAPPDATA'] = Join-Path $dir 'Local'
    $vars['TEMP'] = Join-Path $dir 'TEMP~1' # a ~ as in CI's C:\Users\RUNNER~1: some texts quote such a path
    $vars['TMP'] = Join-Path $dir 'TEMP~1'
    [void]$vars.Remove('GRAB_CONFIG')
    , $vars
}

function Read-Lines([string]$file) {
    if (-not (Test-Path -LiteralPath $file)) { return , [string[]]@() }
    , [IO.File]::ReadAllLines($file, [Text.UTF8Encoding]::new($false))
}

# The cases passing the filters, in file order (each shard is a slice of the serial order): doctest's list, checked against its own count.
function Get-Cases([string]$name, [string[]]$filterArgs) {
    $dir = Join-Path $Work $name
    $out = Join-Path $Work "$name.out.txt"
    $err = Join-Path $Work "$name.err.txt"
    $argv = [string[]](@($filterArgs) + @('--no-colors', '--order-by=file', '--list-test-cases'))
    $child = [GrabShards.Child]::Start($Exe, $argv, $Work, (New-Home $dir), $out, $err)
    try {
        if (-not $child.WaitExit(120000)) { $child.KillAll(1); Stop-Run "listing the cases ($name) took over 2 minutes; see $out" }
        if ($child.ExitCode -ne 0) { Stop-Run "listing the cases ($name) failed with exit code $($child.ExitCode); see $out and $err" }
    } finally { $child.Dispose() }
    $lines = Read-Lines $out
    $sep = '^={20,}$'
    $begin = [Array]::IndexOf($lines, '[doctest] listing all test case names')
    if ($begin -lt 0 -or $begin + 1 -ge $lines.Count -or $lines[$begin + 1] -cnotmatch $sep) { Stop-Run "unexpected case list ($name) in $out" }
    $names = [Collections.Generic.List[string]]::new()
    $i = $begin + 2
    while ($i -lt $lines.Count -and $lines[$i] -cnotmatch $sep) { $names.Add($lines[$i]); $i++ }
    $count = -1
    for ($j = $i; $j -lt $lines.Count; $j++) {
        if ($lines[$j] -cmatch '^\[doctest\] unskipped test cases passing the current filters: (\d+)$') { $count = [int]$Matches[1] }
    }
    if ($count -ne $names.Count) { Stop-Run "the case list ($name) holds $($names.Count) names but doctest counts $count; see $out" }
    , $names
}

# What a run's output says: each case that ended (its --duration line), the summary, and the
# blocks of the cases that failed.
function Read-Run([string]$file) {
    $lines = Read-Lines $file
    $ran = [Collections.Generic.List[string]]::new()
    $seconds = [Collections.Generic.List[double]]::new()
    $summary = $null
    $status = $null
    $blocks = [Collections.Generic.List[string]]::new()
    $block = [Collections.Generic.List[string]]::new()
    $failing = $false
    $flush = {
        if ($failing -and $block.Count) { $blocks.Add(($block -join "`n")) }
        $block.Clear()
        $failing = $false
    }
    foreach ($line in $lines) {
        if ($line -cmatch '^={20,}$') { . $flush; continue }
        $block.Add($line)
        if ($line -cmatch '^(\d+\.\d{6}) s: (.*)$') {
            $seconds.Add([double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture))
            $ran.Add($Matches[2])
        } elseif ($line -cmatch '^\[doctest\] test cases:\s*(\d+) \|\s*(\d+) passed \|\s*(\d+) failed') {
            $summary = [pscustomobject]@{ Total = [int]$Matches[1]; Failed = [int]$Matches[3] }
        } elseif ($line -cmatch '^\[doctest\] Status: (SUCCESS|FAILURE)!') {
            $status = $Matches[1]
        } elseif ($line -cmatch ': (ERROR|FATAL ERROR): |^Test case exceeded time limit|^Should have failed but|^Didn''t fail exactly') {
            # doctest's words for a failed check, an exception, a crash and the decorators' failures
            $failing = $true
        }
    }
    . $flush
    [pscustomobject]@{ Ran = $ran; Seconds = $seconds; Summary = $summary; Status = $status; Blocks = $blocks }
}

# ---- the cases and the shards ---------------------------------------------------------------------

$cases = Get-Cases 'list' ([string[]](@($userArgs) + @("--test-suite-exclude=$serialSuite")))
$serialCases = Get-Cases 'list-serial' ([string[]](@($userArgs) + @("--test-suite=$serialSuite")))
if ($cases.Count + $serialCases.Count -eq 0) { Stop-Run "no test case passes the filters: $($userArgs -join ' ')" }

# The last run's times, by name (a name twice: each in order).
$known = [Collections.Generic.Dictionary[string, Collections.Generic.List[double]]]::new([StringComparer]::Ordinal)
foreach ($line in (Read-Lines $durationsFile)) {
    if ($line -cmatch '^(\d+(?:\.\d+)?)\t(.*)$') {
        if (-not $known.ContainsKey($Matches[2])) { $known[$Matches[2]] = [Collections.Generic.List[double]]::new() }
        $known[$Matches[2]].Add([double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture))
    }
}
$ranges = [Collections.Generic.List[object]]::new()
$k = [Math]::Min($Shards, $cases.Count)
if ($k -gt 0) {
    $weights = [double[]]::new($cases.Count)
    $seen = [Collections.Generic.Dictionary[string, int]]::new([StringComparer]::Ordinal)
    $hits = 0
    $typical = 0.5 # a case the last run didn't have: the median of those it had
    $everyTime = @($known.Values | ForEach-Object { $_ } | Sort-Object)
    if ($everyTime.Count) { $typical = $everyTime[[int]($everyTime.Count / 2)] }
    for ($i = 0; $i -lt $cases.Count; $i++) {
        $n = $cases[$i]
        $nth = 0
        [void]$seen.TryGetValue($n, [ref]$nth)
        $seen[$n] = $nth + 1
        $list = $null
        if ($known.TryGetValue($n, [ref]$list) -and $nth -lt $list.Count) { $weights[$i] = $list[$nth]; $hits++ }
        else { $weights[$i] = $typical }
    }
    $balance = if ($hits) { "by the last run's times ($hits of $($cases.Count) cases known)" } else { 'by count' }
    if (-not $hits) { for ($i = 0; $i -lt $weights.Count; $i++) { $weights[$i] = 1 } }
    $starts = [GrabShards.Child]::Split($weights, $k)
    for ($s = 0; $s -lt $starts.Count; $s++) {
        $first = $starts[$s] + 1 # doctest's --first/--last: 1-based, both included
        $last = if ($s + 1 -lt $starts.Count) { $starts[$s + 1] } else { $cases.Count }
        $ranges.Add([pscustomobject]@{ First = $first; Last = $last })
    }
}
# The ranges cover 1..N, each case once (the shards' own checks hold each to its range).
$next = 1
foreach ($r in $ranges) {
    if ($r.First -ne $next -or $r.Last -lt $r.First) { Stop-Run "the shards' ranges don't cover the cases one after another (at #$next)" }
    $next = $r.Last + 1
}
if ($next -ne $cases.Count + 1) { Stop-Run "the shards' ranges end at #$($next - 1), the cases at #$($cases.Count)" }

Write-Host ("shards: {0} cases in {1} shards ({2}), {3} in the serial group; filters: {4}; timeout {6} min a shard; {5}" -f $cases.Count, $ranges.Count,
    $(if ($ranges.Count) { $balance } else { 'none' }), $serialCases.Count,
    $(if ($userArgs.Count) { $userArgs -join ' ' } else { 'none' }), $Exe, $Timeout)

function Start-Shard([string]$name, [string[]]$rangeArgs, [Collections.Generic.List[string]]$expected, [string]$label) {
    $dir = Join-Path $Work $name
    $out = Join-Path $Work "$name.out.txt"
    $err = Join-Path $Work "$name.err.txt"
    $argv = [string[]](@($userArgs) + @('--no-colors', '--order-by=file', '--duration=true') + @($rangeArgs))
    [pscustomobject]@{
        Name = $name; Label = $label; Expected = $expected; Out = $out; Err = $err
        Child = [GrabShards.Child]::Start($Exe, $argv, $Work, (New-Home $dir), $out, $err)
        Clock = [Diagnostics.Stopwatch]::StartNew(); Seconds = 0.0; TimedOut = $false; ExitCode = $null
        Left = 0; PeakMiB = 0.0; Run = $null; Problems = [Collections.Generic.List[string]]::new()
    }
}

# Waits for every shard; one past -Timeout is killed with everything it started.
function Wait-Shards($list) {
    $limit = [TimeSpan]::FromMinutes($Timeout)
    $open = [Collections.Generic.List[object]]::new()
    foreach ($s in $list) { $open.Add($s) }
    while ($open.Count) {
        foreach ($s in @($open)) {
            $ended = $s.Child.WaitExit(0)
            if (-not $ended -and $s.Clock.Elapsed -gt $limit) {
                $s.TimedOut = $true
                $s.Child.KillAll(258) # WAIT_TIMEOUT
                $ended = $s.Child.WaitExit(30000)
            }
            if ($ended) {
                $s.Seconds = $s.Clock.Elapsed.TotalSeconds
                $s.ExitCode = $s.Child.ExitCode
                $s.Left = [Math]::Max(0, $s.Child.Active)
                $s.PeakMiB = $s.Child.PeakMiB
                if ($s.Left -gt 0) { $s.Child.KillAll(1) } # what a case started and left running
                [void]$open.Remove($s)
            }
        }
        if ($open.Count) { Start-Sleep -Milliseconds 100 }
    }
}

function Test-Shard($s, [int]$total) {
    $s.Run = Read-Run $s.Out
    $r = $s.Run
    $expected = $s.Expected
    # Odd: more than failed checks (doctest's exit code 1 with failures counted), so the output's
    # last lines are shown too.
    $s | Add-Member -NotePropertyName Odd -NotePropertyValue $false -Force
    if ($s.TimedOut) {
        $s.Problems.Add(("timed out after {0:N0} s (-Timeout {1} min) and was killed with what it started" -f $s.Seconds, $Timeout))
        $s.Odd = $true
    } elseif ($s.ExitCode -ne 0) {
        $s.Problems.Add("exit code $($s.ExitCode) (0x$($s.ExitCode.ToString('X8')))")
        if ($s.ExitCode -ne 1 -or -not $r.Summary -or $r.Summary.Failed -eq 0) { $s.Odd = $true }
    }
    if (-not $r.Summary) {
        $s.Problems.Add('no summary: it crashed or was killed before the end')
        $s.Odd = $true
    } else {
        if ($r.Summary.Failed -gt 0) { $s.Problems.Add("$($r.Summary.Failed) failed") }
        if ($r.Summary.Total -ne $total) { $s.Problems.Add("its doctest saw $($r.Summary.Total) cases passing the filters, the list $total") }
        if ($r.Status -ne 'SUCCESS' -and $r.Summary.Failed -eq 0) { $s.Problems.Add("status $($r.Status)") }
    }
    # Exactly its range's cases, each once, in order (doctest's duration line ends each case).
    $same = $r.Ran.Count -eq $expected.Count
    for ($i = 0; $same -and $i -lt $expected.Count; $i++) { $same = [string]::Equals($r.Ran[$i], $expected[$i], [StringComparison]::Ordinal) }
    if (-not $same) {
        $s.Odd = $true
        $at = 0
        while ($at -lt $r.Ran.Count -and $at -lt $expected.Count -and [string]::Equals($r.Ran[$at], $expected[$at], [StringComparison]::Ordinal)) { $at++ }
        if ($at -eq $r.Ran.Count -and $at -lt $expected.Count -and $s.TimedOut) {
            $s.Problems.Add("ran $($r.Ran.Count) of its $($expected.Count) cases; running when killed: `"$($expected[$at])`"")
        } elseif ($at -eq $r.Ran.Count -and $at -lt $expected.Count) {
            $s.Problems.Add("ran $($r.Ran.Count) of its $($expected.Count) cases: none from `"$($expected[$at])`" on")
        } elseif ($at -lt $r.Ran.Count -and $at -lt $expected.Count) {
            $s.Problems.Add("case $($at + 1) of its range should be `"$($expected[$at])`", it ran `"$($r.Ran[$at])`"")
        } else {
            $s.Problems.Add("ran $($r.Ran.Count) cases, its range holds $($expected.Count)")
        }
    }
    if ($s.Left -gt 0) { Write-Host "shards: warning: $($s.Label) left $($s.Left) process(es) running after it ended (killed now): a case didn't end what it started" }
}

$all = [Collections.Generic.List[object]]::new()
try {
    $shardList = [Collections.Generic.List[object]]::new()
    for ($s = 0; $s -lt $ranges.Count; $s++) {
        $r = $ranges[$s]
        $expected = $cases.GetRange($r.First - 1, $r.Last - $r.First + 1)
        $label = "shard {0,2}/{1}" -f ($s + 1), $ranges.Count
        $shard = Start-Shard ("shard-{0:D2}" -f ($s + 1)) @("--first=$($r.First)", "--last=$($r.Last)", "--test-suite-exclude=$serialSuite") $expected $label
        $shard | Add-Member -NotePropertyName Range -NotePropertyValue ("#{0}-#{1}" -f $r.First, $r.Last)
        $shardList.Add($shard)
        $all.Add($shard)
    }
    Wait-Shards $shardList
    foreach ($s in $shardList) { Test-Shard $s $cases.Count }

    if ($serialCases.Count) {
        $serial = Start-Shard 'serial' @("--test-suite=$serialSuite") $serialCases 'serial    '
        $serial | Add-Member -NotePropertyName Range -NotePropertyValue "suite $serialSuite"
        $all.Add($serial)
        Wait-Shards @($serial)
        Test-Shard $serial $serialCases.Count
    }
} finally {
    # Ctrl+C or an error here: nothing the run started stays behind.
    foreach ($s in $all) { if ($s.Child) { $s.Child.KillAll(1); $s.Child.Dispose() } }
}

# ---- the report -----------------------------------------------------------------------------------

$ranTotal = 0
$failedTotal = 0
foreach ($s in $all) {
    $ran = $s.Run.Ran.Count
    $failed = if ($s.Run.Summary) { $s.Run.Summary.Failed } else { 0 }
    $ranTotal += $ran
    $failedTotal += $failed
    $state = if ($s.Problems.Count) { 'FAILED: ' + ($s.Problems -join '; ') } else { 'ok' }
    Write-Host ("{0}  {1,-11} {2,4} cases  {3,4} passed  {4,2} failed  {5,6:N1} s  {6,5:N0} MiB peak  {7}" -f
        $s.Label, $s.Range, $ran, ($ran - $failed), $failed, $s.Seconds, $s.PeakMiB, $state)
}
$bad = @($all | Where-Object { $_.Problems.Count })
$expectedTotal = $cases.Count + $serialCases.Count
foreach ($s in $bad) {
    Write-Host ''
    Write-Host "==== $($s.Label.Trim()) ($($s.Range)): $($s.Problems -join '; ')"
    Write-Host "     output: $($s.Out)"
    Write-Host "     stderr: $($s.Err)"
    $shown = 0
    foreach ($b in $s.Run.Blocks) {
        if ($shown -ge 30) { Write-Host "     ... $($s.Run.Blocks.Count - $shown) more failing cases in $($s.Out)"; break }
        Write-Host $b
        Write-Host ''
        $shown++
    }
    if ($s.Odd) {
        Write-Host '---- the output''s last lines:'
        $outLines = Read-Lines $s.Out
        $outLines | Select-Object -Last 15 | ForEach-Object { Write-Host "  $_" }
        $errLines = Read-Lines $s.Err
        if ($errLines.Count) {
            Write-Host '---- stderr''s last lines:'
            $errLines | Select-Object -Last 15 | ForEach-Object { Write-Host "  $_" }
        }
    }
}
if ($ranTotal -ne $expectedTotal -and -not $bad.Count) {
    # Each shard's own check covers its range, so this would be the runner's own mistake.
    Write-Host "shards: the shards ran $ranTotal cases between them, the lists hold $expectedTotal"
}

# Each case's time, for the next run's balance: the cases that ran this time replace theirs; after a
# focused run (filters) the others' stay, after a whole one the cases gone since go too.
$times = [Collections.Generic.Dictionary[string, Collections.Generic.List[double]]]::new([StringComparer]::Ordinal)
foreach ($s in $all) {
    for ($i = 0; $i -lt $s.Run.Ran.Count; $i++) {
        $n = $s.Run.Ran[$i]
        if (-not $times.ContainsKey($n)) { $times[$n] = [Collections.Generic.List[double]]::new() }
        $times[$n].Add($s.Run.Seconds[$i])
    }
}
foreach ($n in $known.Keys) {
    if (-not $times.ContainsKey($n) -and ($userArgs.Count -or $cases.Contains($n) -or $serialCases.Contains($n))) { $times[$n] = $known[$n] }
}
$text = [Collections.Generic.List[string]]::new()
$text.Add('# grab_tests case times in seconds (tests/run_shards.ps1 balances its shards by them)')
foreach ($n in ($times.Keys | Sort-Object -Culture ([Globalization.CultureInfo]::InvariantCulture))) {
    foreach ($t in $times[$n]) { $text.Add(('{0}{1}{2}' -f $t.ToString('0.000###', [Globalization.CultureInfo]::InvariantCulture), "`t", $n)) }
}
try {
    $temp = "$durationsFile.$PID.tmp"
    [IO.File]::WriteAllLines($temp, $text, [Text.UTF8Encoding]::new($false))
    Move-Item -LiteralPath $temp -Destination $durationsFile -Force
} catch { Write-Warning "case times not saved: $_" }

$wall = $clock.Elapsed.TotalSeconds
if ($bad.Count -or $ranTotal -ne $expectedTotal) {
    Write-Host ("shards: FAILED: {0} of {1} cases ran, {2} failed, {3} of {4} processes failed; {5:N1} s; output kept in {6}" -f
        $ranTotal, $expectedTotal, $failedTotal, $bad.Count, $all.Count, $wall, $Work)
    exit 1
}
Write-Host ("shards: passed: {0} cases ({1} in {2} shards + {3} serial), 0 failed, {4:N1} s" -f
    $ranTotal, $cases.Count, $ranges.Count, $serialCases.Count, $wall)
if ($keepWork) {
    Write-Host "shards: output kept in $Work"
} else {
    for ($i = 0; $i -lt 20 -and (Test-Path -LiteralPath $Work); $i++) {
        try { Remove-Item -LiteralPath $Work -Recurse -Force } catch { Start-Sleep -Milliseconds 250 }
    }
    if (Test-Path -LiteralPath $Work) { Write-Warning "could not remove $Work" }
}
exit 0
