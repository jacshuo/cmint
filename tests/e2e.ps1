#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Cli,
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [string]$Report
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (-not $IsWindows) { throw 'This full E2E runner currently supports Windows; use CTest for portable integration tests.' }
$Repository = Split-Path $PSScriptRoot -Parent
$cli = (Resolve-Path -LiteralPath $Cli).Path
if (-not $VcpkgRoot -or -not (Test-Path -LiteralPath (Join-Path $VcpkgRoot 'scripts\buildsystems\vcpkg.cmake'))) {
    throw 'Set VCPKG_ROOT or pass -VcpkgRoot pointing to a bootstrapped vcpkg checkout.'
}
$VcpkgRoot = (Resolve-Path -LiteralPath $VcpkgRoot).Path
$isArm64 = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq [Runtime.InteropServices.Architecture]::Arm64
$vsArch = if ($isArm64) { 'arm64' } else { 'x64' }
$clCmd = Get-Command 'cl' -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
$clArchMatches = $clCmd -and ($clCmd.Source -match ("[\\/]{0}[\\/]cl\.exe$" -f [regex]::Escape($vsArch)))
$vsInstallRoot = $null
if (${env:ProgramFiles(x86)}) {
    $vswhereProbe = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhereProbe) {
        $vsComponent = if ($isArm64) { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
        $vsInstallRoot = (& $vswhereProbe -latest -products * -requires $vsComponent -property installationPath | Select-Object -First 1)
    }
}
if ((-not (Get-Command 'ninja' -CommandType Application -ErrorAction SilentlyContinue) -or -not $clArchMatches) -and $vsInstallRoot) {
    $vcvarsall = Join-Path $vsInstallRoot 'VC\Auxiliary\Build\vcvarsall.bat'
    if (Test-Path -LiteralPath $vcvarsall) {
        $envDump = & $env:ComSpec /c "call `"$vcvarsall`" $vsArch >nul && set"
        if ($LASTEXITCODE -eq 0) {
            foreach ($line in $envDump) {
                $eq = $line.IndexOf('=')
                if ($eq -gt 0) {
                    [Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), 'Process')
                }
            }
        }
    }
}
$llvmCandidateDirs = [Collections.Generic.List[string]]::new()
if ($vsInstallRoot) {
    if ($isArm64) { $llvmCandidateDirs.Add((Join-Path $vsInstallRoot 'VC\Tools\Llvm\ARM64\bin')) }
    $llvmCandidateDirs.Add((Join-Path $vsInstallRoot 'VC\Tools\Llvm\x64\bin'))
    $llvmCandidateDirs.Add((Join-Path $vsInstallRoot 'VC\Tools\Llvm\bin'))
}
if ($env:ProgramFiles) {
    $llvmCandidateDirs.Add((Join-Path $env:ProgramFiles 'LLVM\bin'))
}
foreach ($llvmDir in $llvmCandidateDirs) {
    if ((Test-Path -LiteralPath $llvmDir) -and (($env:Path -split ';') -notcontains $llvmDir)) {
        $env:Path = "$env:Path;$llvmDir"
    }
}
foreach ($tool in @('cmake', 'ctest', 'ninja', 'cl', 'git')) {
    $null = Get-Command $tool -CommandType Application -ErrorAction Stop
}
$hasClangFormat = [bool](Get-Command 'clang-format' -CommandType Application -ErrorAction SilentlyContinue)
$hasClangTidy = [bool](Get-Command 'clang-tidy' -CommandType Application -ErrorAction SilentlyContinue)
Write-Host "clang-format available: $hasClangFormat; clang-tidy available: $hasClangTidy"
$cmakeExe = (Get-Command 'cmake' -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
if (-not $Report) { $Report = Join-Path $Repository 'build\e2e-results.json' }
$Report = [IO.Path]::GetFullPath($Report)
[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Report)) | Out-Null
$work = Join-Path $Repository ('build\e2e-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$project = Join-Path $work 'project with spaces'
$records = [Collections.Generic.List[object]]::new()
$leafCommands = [Collections.Generic.List[string]]::new()
$script:assertions = 0
$completed = $false
$failure = $null

function Assert([bool]$Condition, [string]$Message) {
    $script:assertions++
    if (-not $Condition) { throw "ASSERTION FAILED: $Message" }
}
function Write-Fixture([string]$Path, [string]$Text) {
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path)) | Out-Null
    [IO.File]::WriteAllText($Path, $Text, [Text.UTF8Encoding]::new($false))
}
function Snapshot([string]$Root) {
    $entries = @(Get-ChildItem -LiteralPath $Root -File -Recurse -Force | Sort-Object FullName | ForEach-Object {
        $_.FullName.Substring($Root.Length) + ':' + (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
    })
    return ($entries -join "`n")
}
function Invoke-Check {
    param([string[]]$Arguments, [string]$ErrorPattern = '', [string]$InputText = '',
          [string]$Executable = $cli, [string]$Directory = $Repository)
    $info = [Diagnostics.ProcessStartInfo]::new($Executable)
    $info.WorkingDirectory = $Directory
    $info.UseShellExecute = $false
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.Environment['VCPKG_ROOT'] = $VcpkgRoot
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    $timer = [Diagnostics.Stopwatch]::StartNew()
    try {
        [void]$process.Start()
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.StandardInput.Write($InputText)
        $process.StandardInput.Close()
        if (-not $process.WaitForExit(240000)) {
            $process.Kill($true)
            $process.WaitForExit()
            throw "Timed out: $Executable $($Arguments -join ' ')"
        }
        $out = $stdout.GetAwaiter().GetResult()
        $err = $stderr.GetAwaiter().GetResult()
        $code = $process.ExitCode
        $timer.Stop()
        $passed = if ($ErrorPattern) { $code -ne 0 -and ($out + $err) -match $ErrorPattern } else { $code -eq 0 }
        $label = "$([IO.Path]::GetFileName($Executable)) $($Arguments -join ' ')"
        $records.Add([ordered]@{ command = $label; arguments = @($Arguments); executable = $Executable; passed = $passed; exit = $code
            seconds = $timer.Elapsed.TotalSeconds; expectedError = $ErrorPattern; stdout = $out; stderr = $err })
        if (-not $passed) { throw "FAILED: $label`nExpected error: $ErrorPattern`nExit: $code`n$out`n$err" }
        Write-Host ("PASS [{0}] {1}" -f $records.Count, $label)
        return [pscustomobject]@{ Out = $out; Err = $err; Code = $code }
    } finally { $process.Dispose() }
}
function Check-Unchanged([string[]]$Arguments, [string]$ErrorPattern = '', [string]$InputText = '') {
    $before = Snapshot $project
    $null = Invoke-Check -Arguments $Arguments -ErrorPattern $ErrorPattern -InputText $InputText
    Assert ((Snapshot $project) -ceq $before) "Operation modified files: $($Arguments -join ' ')"
    Assert (-not (Test-Path -LiteralPath (Join-Path $project '.cmint\lock'))) 'Project lock leaked'
}
function Metadata { return (Get-Content -LiteralPath (Join-Path $project '.cmint\project.json') -Raw | ConvertFrom-Json) }

try {
    # Discover every public subcommand and exercise both supported help forms.
    $null = Invoke-Check @()
    $null = Invoke-Check @('--version')
    $rootHelp = Invoke-Check @('--help')
    $queue = [Collections.Generic.Queue[string[]]]::new()
    foreach ($match in [regex]::Matches($rootHelp.Out, '(?m)^  ([a-z][a-z-]+)\s{2,}')) {
        $queue.Enqueue([string[]]@($match.Groups[1].Value))
    }
    while ($queue.Count) {
        $path = $queue.Dequeue()
        $scoped = Invoke-Check ($path + '--help')
        $alias = Invoke-Check (@('help') + $path)
        Assert ($scoped.Out -ceq $alias.Out) "Help mismatch: $path"
        $children = [regex]::Matches($scoped.Out, '(?m)^  ([a-z][a-z-]+)\s{2,}')
        if ($children.Count -eq 0) { $leafCommands.Add($path -join ' ') }
        foreach ($match in $children) {
            $queue.Enqueue([string[]]($path + $match.Groups[1].Value))
        }
    }
    $null = Invoke-Check @('help', 'not-a-command') 'Unknown'
    $null = Invoke-Check @('completion', 'powershell')
    $null = Invoke-Check @('not-a-command') 'not expected'
    $null = Invoke-Check @('add') 'subcommand'
    $null = Invoke-Check @('new', '--yes') 'requires'
    $null = Invoke-Check @('doctor')
    $preview = Join-Path $work 'preview'
    $null = Invoke-Check @('new', $preview, '--yes', '--no-local', '--dry-run')
    Assert (-not (Test-Path -LiteralPath $preview)) 'New dry run created a directory'
    $null = Invoke-Check @('new', $project, '--name', 'sample', '--yes', '--tests', '--standard', '20', '--git',
                          '--header-extension', 'hpp', '--source-extension', 'cpp')
    Assert (Test-Path -LiteralPath (Join-Path $project '.git')) 'new --git did not initialize a repository'
    $null = Invoke-Check @('show', $project)
    $null = Invoke-Check @('tree', $project)
    $tree = Invoke-Check @('tree', $project, '--json')
    Assert (($tree.Out | ConvertFrom-Json).targets.Count -eq 3) 'Initial target graph differs'
    foreach ($kind in @('target', 'kit', 'class', 'file', 'test')) {
        $null = Invoke-Check @('list', $kind, '-C', $project)
    }
    Check-Unchanged @('new', $project, '--yes', '--no-local') 'new or empty'
    Check-Unchanged @('set', $project, 'standard', '20', '--dry-run')
    Check-Unchanged @('set', $project, 'standard', '99') 'Standard'
    Check-Unchanged @('set', $project, 'version', 'bad') 'Version'
    Check-Unchanged @('set', $project, 'baseline', 'bad') 'baseline'
    Check-Unchanged @('edit', $project, '--dry-run') '' "1`n`n`ny`n"
    Check-Unchanged @('edit', $project) 'cancelled' ''
    $null = Invoke-Check @('edit', $project) -InputText "1`n`n`ny`n"
    foreach ($setting in @(@('name', 'renamed'), @('version', '1.2.3'), @('standard', '17'),
                           @('standard', '20'), @('library-type', 'SHARED'), @('libraryType', 'STATIC'),
                           @('apps', 'sample,secondary'), @('apps', 'sample'), @('tests', 'false'))) {
        $null = Invoke-Check (@('set', $project) + $setting)
    }
    Check-Unchanged @('test', $project) 'Tests are disabled'
    $null = Invoke-Check @('set', $project, 'tests', 'true')

    Check-Unchanged @('add', 'target', 'preview', '-C', $project, '--yes', '--dry-run')
    $null = Invoke-Check @('add', 'target', 'net', '-C', $project, '--type', 'SHARED', '--yes')
    $null = Invoke-Check @('add', 'target', 'worker', '-C', $project, '--type', 'EXECUTABLE', '--yes')
    $null = Invoke-Check @('add', 'kit', 'http', '-C', $project, '--target', 'net', '--visibility', 'public', '--yes')
    $null = Invoke-Check @('add', 'kit', 'cache', '-C', $project, '--target', 'net', '--yes')
    Assert (Test-Path -LiteralPath (Join-Path $project 'libraries\net\src\http\http_kit.cpp')) 'Ordinary kit omitted implementation'
    $exeKit = Invoke-Check @('add', 'kit', 'exegeneric', '-C', $project, '--target', 'sample', '--depends', '-') -InputText "`ny`n"
    Assert ($exeKit.Out -notmatch 'Visibility') 'EXE kit asked for an impossible visibility choice'
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\exegeneric\exegeneric_kit.cpp'))) 'Template kit has implementation'
    Check-Unchanged @('edit', 'kit', 'exegeneric', '-C', $project, '--visibility', 'public', '--yes') 'must be internal'
    $null = Invoke-Check @('remove', 'kit', 'exegeneric', '-C', $project, '--yes')
    $null = Invoke-Check @('add', 'class', 'Request', '-C', $project, '--kit', 'http', '--yes')
    $null = Invoke-Check @('add', 'class', 'Cache', '-C', $project, '--kit', 'cache', '--template', '--yes')
    $null = Invoke-Check @('add', 'class', 'Box', '-C', $project) -InputText "`n`n`ny`n`n`n"
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'libraries\core\src\internal\box.cpp'))) 'Template has a cpp'
    Check-Unchanged @('add', 'class', 'Request', '-C', $project, '--kit', 'http', '--yes') 'already exists'
    Check-Unchanged @('add', 'file', '..\outside.cpp', '-C', $project, '--yes') 'Source path'
    Check-Unchanged @('add', 'file', 'libraries\core\src\internal\con.cpp', '-C', $project, '--yes') 'Reserved'
    Check-Unchanged @('add', 'file', 'libraries\core\src\CORE_LIB.cpp', '-C', $project, '--yes') 'Duplicate file'
    Check-Unchanged @('add', 'file', 'libraries\net\src\internal\cache\bad.hpp', '-C', $project,
                     '--kit', 'cache', '--visibility', 'public', '--yes') 'visibility must match'
    Check-Unchanged @('edit', 'target', 'core', '-C', $project, '--links', 'sample', '--yes') 'Only library'
    $null = Invoke-Check @('edit', 'target', 'net', '-C', $project, '--links', 'core', '--scope', 'PRIVATE', '--yes')
    Check-Unchanged @('edit', 'target', 'core', '-C', $project, '--links', 'net', '--yes') 'cycle'
    $null = Invoke-Check @('edit', 'kit', 'http', '-C', $project, '--depends', 'cache', '--yes')
    Check-Unchanged @('edit', 'kit', 'cache', '-C', $project, '--depends', 'http', '--yes') 'cycle'
    $null = Invoke-Check @('add', 'kit', 'client', '-C', $project, '--target', 'sample', '--depends', 'http', '--yes')
    Check-Unchanged @('edit', 'kit', 'client', '-C', $project, '--depends', 'cache', '--yes') 'Internal kit'
    Check-Unchanged @('remove', 'target', 'net', '-C', $project, '--yes') 'still linked'
    Check-Unchanged @('remove', 'kit', 'http', '-C', $project, '--yes') 'still depended on by kit'
    Check-Unchanged @('remove', 'class', 'Request', '-C', $project) 'Cancelled' "n`n"
    Check-Unchanged @('remove', 'file', 'libraries\net\include\sample\net\http\request.hpp',
                     '-C', $project, '--yes') 'remove class'
    $null = Invoke-Check @('edit', 'kit', 'cache', '-C', $project, '--visibility', 'public', '--yes')
    $null = Invoke-Check @('edit', 'kit', 'cache', '-C', $project, '--visibility', 'internal', '--yes')
    $null = Invoke-Check @('edit', 'class', 'Request', '-C', $project, '--name', 'HttpRequest', '--yes')
    $null = Invoke-Check @('edit', 'kit', 'http', '-C', $project, '--name', 'transport',
                          '--namespace', 'sample::net::transport', '--yes')
    $null = Invoke-Check @('edit', 'target', 'net', '-C', $project, '--name', 'network', '--yes')
    $null = Invoke-Check @('edit', 'target', 'core', '-C', $project, '--name', 'engine', '--yes')
    $null = Invoke-Check @('edit', 'file', 'libraries\engine\include\sample\engine_lib.hpp', '-C', $project,
                          '--name', 'libraries\engine\include\sample\greeting.hh', '--yes')
    $null = Invoke-Check @('edit', 'file', 'libraries\engine\src\engine_lib.cpp', '-C', $project,
                          '--name', 'libraries\engine\src\greeting.cc', '--yes')
    $extra = Join-Path $project 'libraries\engine\src\internal\existing.cpp'
    Write-Fixture $extra "// User source must survive registration.`nint existing() { return 7; }`n"
    $original = [IO.File]::ReadAllText($extra)
    $null = Invoke-Check @('add', 'file', 'libraries\engine\src\internal\existing.cpp', '-C', $project, '--target', 'engine', '--visibility', 'internal', '--yes')
    Assert ([IO.File]::ReadAllText($extra) -ceq $original) 'Registration replaced existing source'
    Check-Unchanged @('edit', 'file', 'libraries\engine\src\greeting.cc', '-C', $project, '--name', 'libraries\engine\src\internal\existing.cpp', '--yes') 'already exists'
    Check-Unchanged @('edit', 'file', 'libraries\engine\src\internal\existing.cpp', '-C', $project, '--name', 'libraries\engine\src\internal\existing.hpp', '--yes') 'role'
    $null = Invoke-Check @('edit', 'file', 'libraries\engine\src\internal\existing.cpp', '-C', $project, '--name', 'libraries\engine\src\internal\renamed.cxx', '--yes')
    Check-Unchanged @('remove', 'file', 'libraries\engine\include\sample\greeting.hh', '-C', $project, '--yes') 'still includes'
    $null = Invoke-Check @('remove', 'file', 'libraries\engine\src\internal\renamed.cxx', '-C', $project, '--yes')
    $null = Invoke-Check @('add', 'file', 'pickable.cpp', '-C', $project, '--target', 'sample', '--yes')
    $null = Invoke-Check @('edit', 'file', 'PICKABLE', '-C', $project, '--name', 'picked.cpp', '--yes')
    Assert (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\picked.cpp')) 'Filename-only rename changed directory'
    Check-Unchanged @('edit', 'file', 'kit.hpp', '-C', $project, '--name', 'changed.hpp', '--yes') 'Ambiguous filename'
    Check-Unchanged @('edit', 'file', '-C', $project) 'Cancelled' "q`n"
    $null = Invoke-Check @('remove', 'file', '-C', $project) -InputText "/picked`n1`ny`n"
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\picked.cpp'))) 'Picker removal missed selected file'

    # Batch add/remove and --force removal with reference diagnostics.
    $null = Invoke-Check @('add', 'file', 'e2e_ref.hpp', 'e2e_user.cpp', '-C', $project, '--target', 'sample', '--yes')
    Assert ((Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ref.hpp')) -and
            (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_user.cpp'))) 'Batch add file missed files'
    [IO.File]::WriteAllText((Join-Path $project 'apps\sample\src\e2e_user.cpp'), "#include `"e2e_ref.hpp`"`n")
    Check-Unchanged @('remove', 'file', 'e2e_ref.hpp', '-C', $project, '--yes') 'apps/sample/src/e2e_user.cpp:1'
    $null = Invoke-Check @('remove', 'file', 'e2e_ref.hpp', '-C', $project, '--yes', '--force')
    Assert ((-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ref.hpp'))) -and
            (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_user.cpp'))) '--force did not remove referenced file cleanly'
    $null = Invoke-Check @('add', 'file', 'e2e_ref.hpp', '-C', $project, '--target', 'sample', '--yes')
    $null = Invoke-Check @('remove', 'file', 'e2e_ref.hpp', 'e2e_user.cpp', '-C', $project, '--yes')
    Assert ((-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ref.hpp'))) -and
            (-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_user.cpp')))) 'Batch remove coupled files failed'
    $null = Invoke-Check @('add', 'file', '-C', $project) -InputText "e2e_ib1.hpp, e2e_ib2.cpp`n-`nsample`n"
    Assert ((Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ib1.hpp')) -and
            (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ib2.cpp'))) 'Interactive batch add file failed'
    $null = Invoke-Check @('remove', 'file', '-C', $project) -InputText "/e2e_ib`n1,2`ny`n"
    Assert ((-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ib1.hpp'))) -and
            (-not (Test-Path -LiteralPath (Join-Path $project 'apps\sample\src\e2e_ib2.cpp')))) 'Interactive batch remove file failed'
    $null = Invoke-Check @('add', 'kit', 'e2e_k1', 'e2e_k2', '-C', $project, '--target', 'sample', '--no-template', '--depends', '-', '--yes')
    $null = Invoke-Check @('add', 'class', 'E2eC1', 'E2eC2', '-C', $project, '--kit', 'e2e_k1', '--yes')
    $null = Invoke-Check @('remove', 'class', 'E2eC1', 'E2eC2', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'kit', 'e2e_k1', 'e2e_k2', '-C', $project, '--yes')
    $null = Invoke-Check @('add', 'target', 'e2e_t1', 'e2e_t2', '-C', $project, '--type', 'STATIC', '--yes')
    $null = Invoke-Check @('edit', 'target', 'e2e_t2', '-C', $project, '--add-link', 'e2e_t1')
    $null = Invoke-Check @('edit', 'target', 'e2e_t2', '-C', $project, '--remove-link', 'e2e_t1')
    $null = Invoke-Check @('edit', 'target', 'e2e_t2', '-C', $project, '--add-link', 'e2e_t1', '--yes')
    $null = Invoke-Check @('edit', 'target', 'e2e_t1', '-C', $project, '--name', 'e2e_t1_ren', '--namespace', 'sample::e2e_t1_ren', '--yes')
    Assert ((Test-Path -LiteralPath (Join-Path $project 'libraries\e2e_t1_ren\include\sample\e2e_t1_ren\e2e_t1_ren_lib.hpp')) -and
            (-not (Test-Path -LiteralPath (Join-Path $project 'libraries\e2e_t1')))) 'Target rename did not relocate root/includePrefix cleanly'
    $null = Invoke-Check @('add', 'test', 'e2e_u1', '-C', $project, '--target', 'e2e_t1_ren', '--type', 'unit', '--yes')
    $null = Invoke-Check @('remove', 'target', 'e2e_t1_ren', '-C', $project, '--force', '--yes')
    Assert ((-not (Test-Path -LiteralPath (Join-Path $project 'libraries\e2e_t1_ren'))) -and
            (-not (Test-Path -LiteralPath (Join-Path $project 'tests\e2e_u1')))) 'Force remove target left files or failed to unlink'
    $null = Invoke-Check @('remove', 'target', 'e2e_t2', '-C', $project, '--yes')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'libraries\e2e_t2\src\e2e_t2_lib.cpp'))) 'Batch target/test cleanup left files'
    $pickerProject = Join-Path $work 'interactive selections'
    $null = Invoke-Check @('new', $pickerProject, '--name', 'browse', '--yes', '--no-local')
    foreach ($index in 1..14) {
        $null = Invoke-Check @('add', 'target', "choice$index", '-C', $pickerProject, '--yes')
        $null = Invoke-Check @('add', 'kit', "choice$index", '-C', $pickerProject, '--target', 'browse', '--yes')
    }
    $retryLinks = Invoke-Check @('edit', 'target', 'core', '-C', $pickerProject,
        '--name', 'core', '--namespace', 'browse', '--type', 'STATIC', '--links', 'browse') -InputText "/choice`nn`n13`n"
    Assert ($retryLinks.Out -match 'Only library targets can be linked' -and $retryLinks.Out -match 'page 2/2') 'Library retry/paging failed'
    $cycle = Invoke-Check @('edit', 'target', 'choice13', '-C', $pickerProject,
        '--name', 'choice13', '--namespace', 'browse::choice13', '--type', 'STATIC', '--links', 'core') -InputText "-`n"
    Assert ($cycle.Out -match 'Target dependency cycle') 'Cyclic links did not retry'
    $null = Invoke-Check @('edit', 'kit', 'choice1', '-C', $pickerProject, '--depends', 'choice2', '--yes')
    $cycle = Invoke-Check @('edit', 'kit', 'choice2', '-C', $pickerProject,
        '--name', 'choice2', '--namespace', 'browse::choice2', '--depends', 'choice1') -InputText "-`n"
    Assert ($cycle.Out -match 'Kit dependency cycle') 'Cyclic kits did not retry'
    $null = Invoke-Check @('add', 'file', 'picked.cxx', '-C', $pickerProject) -InputText "/missing`n/choice`nn`n999`n13`n"
    Assert (Test-Path -LiteralPath (Join-Path $pickerProject 'apps\browse\src\choice13\picked.cxx')) 'Paged kit picker chose the wrong owner'
    $null = Invoke-Check @('edit', 'target', '-C', $pickerProject, '--name', 'selected',
        '--namespace', 'browse::choice14', '--type', 'STATIC', '--links', '-') -InputText "/choice`nn`n14`n"
    $null = Invoke-Check @('add', 'class', 'Picked', '-C', $pickerProject,
        '--target', 'browse', '--kit', '-', '--template', '--yes')
    $null = Invoke-Check @('edit', 'class', '-C', $pickerProject, '--name', 'Selected') -InputText "/picked`n1`n"
    Assert (Test-Path -LiteralPath (Join-Path $pickerProject 'apps\browse\src\selected.hxx')) 'Class picker rename was not persisted'
    $beforeCancel = Snapshot $pickerProject
    foreach ($kind in @('target', 'kit', 'class')) {
        $null = Invoke-Check @('remove', $kind, '-C', $pickerProject) 'Cancelled' "q`n"
        $null = Invoke-Check @('edit', $kind, '-C', $pickerProject) 'Input ended' ''
    }
    $null = Invoke-Check @('edit', 'target', 'core', '-C', $pickerProject,
        '--name', 'core', '--namespace', 'browse', '--type', 'STATIC', '--links', 'browse') 'Cancelled' "q`n"
    Assert ((Snapshot $pickerProject) -ceq $beforeCancel) 'Cancelled/EOF selections wrote project changes'
    $page = Invoke-Check @('list', 'file', '-C', $project, '--page-size', '2')
    Assert (([regex]::Matches($page.Out, '(?m)^  +[0-9]+  ')).Count -eq 2) 'List ignored page size'
    $jsonFiles = Invoke-Check @('list', 'file', '-C', $project, '--filter', 'kit.hpp', '--json')
    Assert (@($jsonFiles.Out | ConvertFrom-Json).Count -gt 1) 'JSON search lost matching files'
    $null = Invoke-Check @('remove', 'class', 'Box', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'kit', 'client', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'target', 'worker', '-C', $project, '--yes')
    $null = Invoke-Check @('tree', $project, '--files')

    $defaults = Join-Path $work 'extension-defaults'
    $null = Invoke-Check @('new', $defaults, '--name', 'defaults', '--yes', '--tests')
    $null = Invoke-Check @('add', 'kit', 'normal', '-C', $defaults, '--target', 'core', '--yes')
    $null = Invoke-Check @('add', 'kit', 'generic', '-C', $defaults, '--target', 'core', '--template', '--yes')
    $null = Invoke-Check @('add', 'class', 'Item', '-C', $defaults, '--kit', 'normal', '--yes')
    Assert (Test-Path -LiteralPath (Join-Path $defaults 'libraries\core\include\defaults\core_lib.hxx')) 'Default header suffix is not hxx'
    Assert (Test-Path -LiteralPath (Join-Path $defaults 'libraries\core\src\internal\normal\normal_kit.cxx')) 'Default internal kit implementation suffix/path mismatch'
    Assert (Test-Path -LiteralPath (Join-Path $defaults 'libraries\core\src\internal\normal\item.cxx')) 'Class did not inherit project suffixes'
    Assert (-not (Test-Path -LiteralPath (Join-Path $defaults 'libraries\core\src\internal\generic\generic_kit.cxx'))) 'Generic kit should be header-only'
    $null = Invoke-Check @('test', $defaults)
    $null = Invoke-Check @('new', (Join-Path $work 'invalid-suffix'), '--yes', '--no-local', '--source-extension', 'txt') 'Unsupported sourceExtension'

    $null = Invoke-Check @('deps')
    $null = Invoke-Check @('deps', 'list', '-C', $project)
    $null = Invoke-Check @('deps', 'list', '-C', $project, '--json')
    Check-Unchanged @('deps', 'add', '.', '-C', $project, '--yes', '--no-install') 'Use -C/--directory'
    Check-Unchanged @('deps', 'add', 'fmt', '-C', $project, '--yes', '--dry-run')
    $null = Invoke-Check @('deps', 'add', 'fmt[header-only]', '-C', $project, '--target', 'sample',
                          '--scope', 'PUBLIC', '--no-default-features', '--yes', '--no-install')
    Check-Unchanged @('deps', 'add', 'fmt', '-C', $project, '--yes', '--no-install') 'already exists'
    $depsGraph = Invoke-Check @('deps', 'list', '-C', $project)
    Assert ($depsGraph.Out -match 'fmt\[header-only\]' -and $depsGraph.Out -match 'target: sample') 'deps list ASCII graph missing fmt'
    $null = Invoke-Check @('deps', 'edit', 'fmt', '-C', $project, '--add-kit', 'transport', '--scope', 'PUBLIC', '--yes', '--no-install')
    $depsEdit = Invoke-Check @('deps', 'edit', '-C', $project, '--no-install') -InputText "1`nedit-visibility`nnetwork`nPRIVATE`nremove-link`nkit:transport`nsave`n"
    Assert ($depsEdit.Out -match 'Dependencies \(1\)' -and $depsEdit.Out -match 'kit: transport') 'Interactive deps edit graph failed'
    Check-Unchanged @('deps', 'edit', '-C', $project, '--no-install') 'Cancelled' "1`nremove-link`ntarget:sample`ncancel`n"
    Check-Unchanged @('set', $project, 'vcpkg', 'false') 'Dependencies require'
    Check-Unchanged @('deps', 'remove', 'fmt', '-C', $project, '--yes', '--dry-run')
    $null = Invoke-Check @('deps', 'remove', 'fmt', '-C', $project, '--yes', '--no-install')
    $null = Invoke-Check @('deps', 'add', 'zlib', '-C', $project, '--package', 'ZLIB',
                          '--targets', 'ZLIB::ZLIB', '--mode', 'MODULE', '--target', 'engine', '--yes', '--no-install')
    $null = Invoke-Check @('deps', 'remove', 'zlib', '-C', $project, '--yes', '--no-install')
    $null = Invoke-Check @('deps', 'add', 'custom-port', '-C', $project, '--package', '-', '--yes', '--no-install')
    $null = Invoke-Check @('deps', 'remove', 'custom-port', '-C', $project, '--yes', '--no-install')
    Check-Unchanged @('deps', 'add', 'unknown-port', '-C', $project, '--yes', '--no-install') 'Unknown CMake mapping'
    Check-Unchanged @('deps', 'remove', 'absent', '-C', $project, '--yes', '--no-install') 'not found'
    $machine = Get-Content -LiteralPath (Join-Path $project '.cmint\local.json') -Raw | ConvertFrom-Json
    $triplet = $machine.architecture + '-windows-static'
    $null = Invoke-Check @('local', $project, '--yes', '--vcpkg-root', $VcpkgRoot, '--triplet', $triplet)
    Check-Unchanged @('baseline', $project, '--dry-run')
    $null = Invoke-Check @('baseline', $project)
    Assert ((Metadata).baseline -match '^[0-9a-f]{40}$') 'Baseline not persisted'
    $null = Invoke-Check @('set', $project, 'baseline', '-')
    $null = Invoke-Check @('set', $project, 'vcpkg', 'false')
    Check-Unchanged @('baseline', $project) 'Enable vcpkg'
    Check-Unchanged @('local', $project, '--toolchain', '999', '--yes') 'Unknown toolchain'
    Check-Unchanged @('local', $project, '--build-type', 'Release', '--dry-run')
    Check-Unchanged @('local', $project, '--sanitizer', 'address', '--yes') 'Windows sanitizer'
    $sanitizerRetry = Invoke-Check @('local', $project, '--sanitizer', 'address') -InputText "1`n"
    Assert ($sanitizerRetry.Out -match 'Windows sanitizer' -and
        (Get-Content (Join-Path $project '.cmint\local.json') -Raw | ConvertFrom-Json).sanitizer -eq 'none') 'Unsupported sanitizer did not allow reselection'
    Check-Unchanged @('local', $project) 'Cancelled' "q`n"
    $localChoices = Invoke-Check @('local', $project) -InputText "/missing-toolchain`n/`n`nbad-build`n/`n`nbad-sanitizer`n/`n`n`n`n/missing-triplet`n/`n`n"
    Assert ($localChoices.Out -match '0 matches' -and $localChoices.Out -match 'No matches' -and
            $localChoices.Out -match 'vcpkg triplet') 'Local choices did not search and recover'
    $null = Invoke-Check @('local', $project, '--yes', '--build-type', 'Debug', '--lto', 'off')

    # Regeneration, damaged snapshots, contention, and rollback.
    $cmake = Join-Path $project 'CMakeLists.txt'
    $view = Join-Path $project '.cmint\project.json'
    $state = Join-Path $project '.cmint\state.json'
    $localState = Join-Path $project '.cmint\local-state.json'
    $business = Join-Path $project 'libraries\engine\src\greeting.cc'
    $businessText = [IO.File]::ReadAllText($business) + "// Preserved custom code.`n"
    Write-Fixture $business $businessText
    Write-Fixture $cmake 'broken generated cmake'
    Write-Fixture $view 'broken generated json'
    $null = Invoke-Check @('show', $project)
    $repair = Invoke-Check @('set', $project, 'version', '1.2.4')
    Assert (([regex]::Matches($repair.Err, 'Warning:')).Count -eq 1) 'Expected a single overwrite warning'
    Assert ([IO.File]::ReadAllText($business) -ceq $businessText) 'Regeneration damaged business source'
    [IO.File]::Delete($cmake)
    $repair = Invoke-Check @('set', $project, 'version', '1.2.5')
    Assert (Test-Path -LiteralPath $cmake) 'Missing CMake not regenerated'
    foreach ($path in @($state, $localState)) {
        $saved = [IO.File]::ReadAllText($path)
        try {
            Write-Fixture $path '{broken'
            Check-Unchanged @('set', $project, 'version', '9.9.9') 'Invalid JSON'
        } finally { Write-Fixture $path $saved }
    }
    $saved = [IO.File]::ReadAllText($state)
    try {
        $bad = $saved | ConvertFrom-Json -AsHashtable
        $bad.schema = 999
        Write-Fixture $state ($bad | ConvertTo-Json -Depth 100)
        Check-Unchanged @('show', $project) 'Unsupported managed state schema'
        $bad = $saved | ConvertFrom-Json -AsHashtable
        $bad.files['../escape.txt'] = 'bad'
        Write-Fixture $state ($bad | ConvertTo-Json -Depth 100)
        Check-Unchanged @('set', $project, 'version', '9.9.9') 'Unsafe managed path'
        Assert (-not (Test-Path -LiteralPath (Join-Path $work 'escape.txt'))) 'Path escaped project'
        $bad = $saved | ConvertFrom-Json -AsHashtable
        $registry = $bad.files['.cmint/project.json'] | ConvertFrom-Json -AsHashtable
        $registry.schema = 1
        $bad.files['.cmint/project.json'] = $registry | ConvertTo-Json -Depth 100
        Write-Fixture $state ($bad | ConvertTo-Json -Depth 100)
        Check-Unchanged @('show', $project) 'Unsupported project schema'
        [IO.File]::Delete($state)
        Check-Unchanged @('set', $project, 'version', '9.9.9') 'Not a managed'
    } finally { Write-Fixture $state $saved }
    $outside = Join-Path $work 'junction-target'
    $junction = Join-Path $project 'libraries\engine\src\redirect'
    [IO.Directory]::CreateDirectory($outside) | Out-Null
    Write-Fixture (Join-Path $outside 'sentinel.txt') 'untouched'
    $null = New-Item -ItemType Junction -Path $junction -Target $outside
    try {
        $null = Invoke-Check @('add', 'file', 'libraries\engine\src\redirect\blocked.cpp', '-C', $project,
                              '--target', 'engine', '--yes') 'symlink/reparse'
        Assert ([IO.File]::ReadAllText((Join-Path $outside 'sentinel.txt')) -ceq 'untouched') 'Junction target changed'
        Assert (-not (Test-Path -LiteralPath (Join-Path $outside 'blocked.cpp'))) 'Wrote through junction'
    } finally { [IO.Directory]::Delete($junction) }
    $lock = Join-Path $project '.cmint\lock'
    [IO.Directory]::CreateDirectory($lock) | Out-Null
    try {
        $before = Snapshot $project
        $null = Invoke-Check @('set', $project, 'version', '9.9.9') 'locked'
        Assert ((Snapshot $project) -ceq $before) 'Contended operation changed files'
        Assert (Test-Path -LiteralPath $lock) 'Contender removed the owner lock'
    } finally { [IO.Directory]::Delete($lock) }
    $handle = [IO.File]::Open($cmake, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try { Check-Unchanged @('set', $project, 'version', '9.9.9') 'Update failed.*Cannot replace' }
    finally { $handle.Dispose() }
    Assert (@(Get-ChildItem -LiteralPath $project -Filter '*.tmp' -File -Recurse -Force).Count -eq 0) 'Temporary write leaked'
    $saved = [IO.File]::ReadAllText($cmake)
    [IO.File]::Delete($cmake)
    [IO.Directory]::CreateDirectory($cmake) | Out-Null
    try { Check-Unchanged @('set', $project, 'version', '9.9.9') 'not a regular file' }
    finally { [IO.Directory]::Delete($cmake); Write-Fixture $cmake $saved }
    $collision = Join-Path $project '.cmint\cmake\targets\collision.cmake'
    Write-Fixture $collision '# unowned'
    try { Check-Unchanged @('add', 'target', 'collision', '-C', $project, '--yes') 'unowned' }
    finally { [IO.File]::Delete($collision) }
    [IO.File]::Delete($business)
    try {
        $null = Invoke-Check @('tree', $project, '--files')
        Check-Unchanged @('set', $project, 'version', '9.9.9') 'Registered source missing'
    } finally { Write-Fixture $business $businessText }
    $formatStyle = Join-Path $project '.clang-format'
    $style = [IO.File]::ReadAllText($formatStyle) + "`n# User formatting preference`n"
    Write-Fixture $formatStyle $style
    $null = Invoke-Check @('set', $project, 'standard', '20')
    Assert ([IO.File]::ReadAllText($formatStyle) -ceq $style) 'User style replaced'

    # Managed tests own independent targets/files, while command tests reuse an executable.
    Check-Unchanged @('add', 'test', 'core-check', '-C', $project, '--target', 'engine', '--yes', '--dry-run')
    Check-Unchanged @('add', 'test', '-C', $project) 'Cancelled' "q`n"
    $null = Invoke-Check @('add', 'test', 'core-check', '-C', $project, '--target', 'engine', '--yes')
    $null = Invoke-Check @('add', 'test', 'app-check', '-C', $project, '--target', 'sample', '--yes')
    $null = Invoke-Check @('add', 'kit', 'test-fixtures', '-C', $project, '--target', 'core-check', '--yes')
    $null = Invoke-Check @('add', 'file', 'helper.cpp', '-C', $project, '--target', 'core-check', '--yes')
    $null = Invoke-Check @('edit', 'file', 'tests/core-check/src/core_check_test.cpp', '-C', $project, '--name', 'checks.cpp', '--yes')
    $argumentCheck = @'
#include <string>
int main(int argc, char** argv) {
    const char* expected[] = {"hello world", "semi;colon", "${literal}", "quoted\"value", "back\\slash", "", "\nleading", "]=]"};
    if (argc != 9) return 1;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) != expected[i - 1]) return i + 1;
    return 0;
}
'@
    Write-Fixture (Join-Path $project 'tests\core-check\src\checks.cpp') $argumentCheck
    $testArgs = '["hello world","semi;colon","${literal}","quoted\"value","back\\slash","","\nleading","]=]"]'
    $null = Invoke-Check @('edit', 'test', 'core-check', '-C', $project, '--name', 'core-verify',
                          '--args', $testArgs, '--timeout', '40', '--yes')
    Assert ([IO.File]::ReadAllText((Join-Path $project 'tests\core-verify\src\checks.cpp')) -ceq $argumentCheck) 'Test rename changed content'
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'tests\core-check\src\checks.cpp'))) 'Test rename left old source'
    Check-Unchanged @('remove', 'target', 'core-verify', '-C', $project, '--yes') 'manage a test runner'
    Check-Unchanged @('remove', 'target', 'sample', '-C', $project, '--yes') 'still has test'
    Check-Unchanged @('edit', 'test', 'core-verify', '-C', $project, '--timeout', '0', '--yes') 'timeout'
    Check-Unchanged @('edit', 'test', 'core-verify', '-C', $project, '--args', '[false]', '--yes') 'string array'
    Check-Unchanged @('edit', 'test', 'core-verify', '-C', $project, '--name', 'app-check', '--yes') 'duplicate test'
    $listed = Invoke-Check @('list', 'test', '-C', $project, '--target', 'engine', '--filter', 'verify', '--json')
    Assert (($listed.Out | ConvertFrom-Json)[0].runner -eq 'core-verify') 'Test list filters or runner differ'
    $null = Invoke-Check @('list', 'test', '-C', $project, '--page-size', '1', '--page', '2')
    $null = Invoke-Check @('edit', 'test', 'app-check', '-C', $project, '--enabled', 'false', '--yes')
    Check-Unchanged @('test', $project, '--name', 'app-check', '--yes') 'No unique enabled test'
    $null = Invoke-Check @('test', $project, '--name', 'core-verify', '--yes')
    $null = Invoke-Check @('edit', 'test', 'core-verify', '-C', $project, '--timeout', '1', '--yes')
    Write-Fixture (Join-Path $project 'tests\core-verify\src\checks.cpp') "#include <chrono>`n#include <thread>`nint main() { std::this_thread::sleep_for(std::chrono::seconds(3)); }`n"
    $null = Invoke-Check @('test', $project, '--name', 'core-verify', '--yes') 'Timeout'
    Write-Fixture (Join-Path $project 'tests\core-verify\src\checks.cpp') $argumentCheck
    $null = Invoke-Check @('edit', 'test', 'core-verify', '-C', $project, '--timeout', '40', '--yes')
    $null = Invoke-Check @('edit', 'test', 'app-check', '-C', $project, '--enabled', 'true', '--yes')
    $null = Invoke-Check @('test', $project, '--select') -InputText "/app-check`n1`n"
    $null = Invoke-Check @('deps', 'add', 'nlohmann-json', '-C', $project, '--target', 'core-verify', '--yes')
    $null = Invoke-Check @('add', 'file', 'json_test.cpp', '-C', $project, '--target', 'core-verify', '--yes')
    Write-Fixture (Join-Path $project 'tests\core-verify\src\json_test.cpp') "#include <nlohmann/json.hpp>`nint json_test() { return nlohmann::json::array().empty() ? 0 : 1; }`n"
    $null = Invoke-Check @('test', $project, '--name', 'core-verify', '--yes')
    $package = [IO.File]::ReadAllText((Join-Path $project '.cmint\cmake\PackageConfig.cmake.in'))
    Assert ($package -notmatch 'find_dependency\(nlohmann_json') 'Test-only dependency leaked into installed library package'
    $null = Invoke-Check @('remove', 'file', 'tests/core-verify/src/json_test.cpp', '-C', $project, '--yes')
    $null = Invoke-Check @('deps', 'remove', 'nlohmann-json', '-C', $project, '--yes')
    $null = Invoke-Check @('set', $project, 'vcpkg', 'false')
    $null = Invoke-Check @('remove', 'test', 'core-verify', '-C', $project, '--yes', '--dry-run')
    $null = Invoke-Check @('remove', 'test', 'core-verify', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'test', 'app-check', '-C', $project, '--yes')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'tests\core-verify\src\checks.cpp'))) 'Test removal left registered file'
    Assert ((Metadata).testCases.Count -eq 1) 'Test removal damaged initial smoke'

    # Actual configure/build/test/run, including pass-through args, upward root discovery, clean, and failure checks.
    $null = Invoke-Check @('configure', $project)
    $null = Invoke-Check @('sync', $project)
    $database = Get-Content -LiteralPath (Join-Path $project 'compile_commands.json') -Raw | ConvertFrom-Json
    Assert ($database.Count -ge 5) 'Compilation database is incomplete'
    $null = Invoke-Check @('build', $project)
    $null = Invoke-Check @('test', $project)
    $null = Invoke-Check @('run', '-C', $project)
    $null = Invoke-Check @('run', '-C', $project, '--no-build', '--', '--help')
    $subShow = Invoke-Check @('show') -Directory (Join-Path $project 'apps\sample\src')
    Assert ($subShow.Out -match '"name": "renamed"') 'Upward show from subdirectory failed'
    $null = Invoke-Check @('set', 'version', '1.2.6') -Directory (Join-Path $project 'apps\sample\src')
    $null = Invoke-Check @('local', $project, '--yes', '--launcher', 'auto')
    $null = Invoke-Check @('local', $project, '--yes', '--launcher', 'off')
    $null = Invoke-Check @('clean', '-C', $project, '--dry-run')
    Assert (Test-Path -LiteralPath (Join-Path $project 'build')) 'clean --dry-run removed build'
    $null = Invoke-Check @('clean', '-C', $project)
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'build'))) 'clean left build directory'
    $null = Invoke-Check @('run', '-C', $project)
    Write-Fixture $business ($businessText + "`nthis is not valid C++;`n")
    try { $null = Invoke-Check @('build', $project) 'failed with exit code' }
    finally { Write-Fixture $business $businessText }
    $smoke = Join-Path $project 'tests\smoke.cpp'
    $smokeText = [IO.File]::ReadAllText($smoke)
    Write-Fixture $smoke "int main() { return 1; }`n"
    try { $null = Invoke-Check @('test', $project) 'tests failed' }
    finally { Write-Fixture $smoke $smokeText }
    $null = Invoke-Check @('test', $project)
    if ($hasClangFormat) {
        $null = Invoke-Check @('format', $project, '--check') 'clang-format failed'
        $null = Invoke-Check @('format', $project)
        $null = Invoke-Check @('format', $project, '--check')
        $null = Invoke-Check @('undo', '-C', $project)
        $null = Invoke-Check @('format', $project, '--check') 'clang-format failed'
        $null = Invoke-Check @('redo', '-C', $project)
        $null = Invoke-Check @('format', $project, '--check')
    } else {
        Write-Host 'SKIP: clang-format not found; skipping format check'
    }
    if ($hasClangTidy) {
        $null = Invoke-Check @('lint', $project)
    } else {
        Write-Host 'SKIP: clang-tidy not found; skipping lint check'
    }
    $null = Invoke-Check @('local', $project, '--yes', '--build-type', 'Release', '--lto', 'on')
    $null = Invoke-Check @('test', $project)

    # Real vcpkg manifest installation and imported target compilation.
    $null = Invoke-Check @('deps', 'add', 'nlohmann-json', '-C', $project, '--target', 'engine', '--scope', 'PUBLIC', '--yes')
    $null = Invoke-Check @('baseline', $project)
    $null = Invoke-Check @('add', 'file', 'libraries\engine\src\internal\json_probe.cpp', '-C', $project, '--target', 'engine', '--visibility', 'internal', '--yes')
    Write-Fixture (Join-Path $project 'libraries\engine\src\internal\json_probe.cpp') "#include <nlohmann/json.hpp>`nint json_probe() { return nlohmann::json::array().empty() ? 0 : 1; }`n"
    $null = Invoke-Check @('test', $project)
    $null = Invoke-Check @('remove', 'file', 'libraries\engine\src\internal\json_probe.cpp', '-C', $project, '--yes')
    $null = Invoke-Check @('deps', 'remove', 'nlohmann-json', '-C', $project, '--yes')
    $null = Invoke-Check @('set', $project, 'vcpkg', 'false')
    $null = Invoke-Check @('set', $project, 'baseline', '-')
    $null = Invoke-Check @('edit', 'target', 'sample', '-C', $project, '--links', 'engine', '--yes')
    $null = Invoke-Check @('remove', 'target', 'network', '-C', $project, '--yes')
    $null = Invoke-Check @('test', $project)

    # A header referenced only by the generated smoke test must not be deleted.
    $null = Invoke-Check @('add', 'file', 'libraries\engine\include\sample\only_test.hpp', '-C', $project,
                          '--target', 'engine', '--visibility', 'public', '--yes')
    Write-Fixture $smoke ("#include <sample/only_test.hpp>`n" + $smokeText)
    try {
        Check-Unchanged @('remove', 'file', 'libraries\engine\include\sample\only_test.hpp', '-C', $project, '--yes') 'still includes'
    } finally { Write-Fixture $smoke $smokeText }
    $null = Invoke-Check @('remove', 'file', 'libraries\engine\include\sample\only_test.hpp', '-C', $project, '--yes')
    $databasePath = Join-Path $project 'build\local\compile_commands.json'
    $saved = [IO.File]::ReadAllText($databasePath)
    $rootDatabase = [IO.File]::ReadAllText((Join-Path $project 'compile_commands.json'))
    try {
        foreach ($invalid in @('{broken', '[]', '{}', '[{}]')) {
            Write-Fixture $databasePath $invalid
            $null = Invoke-Check @('sync', $project) 'Invalid JSON|invalid compile database'
            Assert ([IO.File]::ReadAllText((Join-Path $project 'compile_commands.json')) -ceq $rootDatabase) 'Bad database replaced good root copy'
        }
    } finally { Write-Fixture $databasePath $saved }
    $null = Invoke-Check @('sync', $project)
    $null = Invoke-Check @('test', $project)

    # INTERFACE target, defines, system-libs, warnings-as-errors, status --sync, and install.
    $null = Invoke-Check @('add', 'target', 'hdrlib', '-C', $project, '--type', 'INTERFACE', '--defines', 'HDR_MAGIC=41', '--yes')
    $null = Invoke-Check @('edit', 'target', 'hdrlib', '-C', $project, '--add-define', 'HDR_MAGIC=42,HDR_TEMP=1', '--yes')
    $null = Invoke-Check @('edit', 'target', 'hdrlib', '-C', $project, '--remove-define', 'HDR_TEMP', '--yes')
    Check-Unchanged @('edit', 'target', 'hdrlib', '-C', $project, '--remove-define', 'ABSENT_MACRO', '--yes') 'Define not found'
    $null = Invoke-Check @('edit', 'target', 'sample', '-C', $project, '--links', 'engine,hdrlib', '--warnings-as-errors', 'true', '--yes')
    $ideCreated = Join-Path $project 'apps\sample\src\ide_created.cpp'
    Write-Fixture $ideCreated "#include <sample/hdrlib/hdrlib_lib.hpp>`n#if HDR_MAGIC != 42`n#error `"HDR_MAGIC define not propagated`"`n#endif`nint ide_created() { sample::hdrlib::initialize(); return 0; }`n"
    $st = Invoke-Check @('status', '-C', $project, '--json')
    Assert ($st.Out -match 'ide_created\.cpp') 'status --json missed untracked IDE file'
    $null = Invoke-Check @('status', '-C', $project, '--sync', '--dry-run', '--yes')
    $null = Invoke-Check @('status', '-C', $project, '--sync', '--yes')
    $null = Invoke-Check @('build', $project)
    $sdkOut = Join-Path $work 'sdk-out'
    $null = Invoke-Check @('install', '-C', $project, '--prefix', $sdkOut)
    Assert (Test-Path -LiteralPath (Join-Path $sdkOut 'include\sample\hdrlib\hdrlib_lib.hpp')) 'install missed INTERFACE target header'
    Assert (Test-Path -LiteralPath (Join-Path $sdkOut 'bin\sample.exe')) 'install missed executable'
    [IO.File]::Delete($ideCreated)
    $null = Invoke-Check @('status', '-C', $project, '--sync', '--yes')

    # Option A status --sync: co-located internal files + internal kit + stray header skipped + logical target build (-t engine).
    $null = Invoke-Check @('add', 'kit', 'scratch_int', '-C', $project, '--target', 'engine', '--visibility', 'internal', '--yes')
    $manH = Join-Path $project 'libraries\engine\src\internal\manual_util.hpp'
    $manC = Join-Path $project 'libraries\engine\src\internal\manual_util.cpp'
    $kitH = Join-Path $project 'libraries\engine\src\internal\scratch_int\kit_extra.hpp'
    $strayH = Join-Path $project 'libraries\engine\src\stray.hpp'
    Write-Fixture $manH "#pragma once`ninline int manual_util_fn() { return 11; }`n"
    Write-Fixture $manC "#include `"manual_util.hpp`"`nint manual_util_cpp() { return manual_util_fn(); }`n"
    Write-Fixture $kitH "#pragma once`ninline int kit_extra_fn() { return 22; }`n"
    Write-Fixture $strayH "#pragma once`n"
    $optAStatus = (Invoke-Check @('status', '-C', $project, '--json')).Out | ConvertFrom-Json
    $untrackedPaths = @($optAStatus.untrackedFiles | ForEach-Object { $_.path })
    $straySkip = @($optAStatus.skippedFiles | Where-Object { $_.path -eq 'libraries/engine/src/stray.hpp' })
    Assert (($untrackedPaths -contains 'libraries/engine/src/internal/manual_util.hpp') -and
            ($untrackedPaths -contains 'libraries/engine/src/internal/manual_util.cpp') -and
            ($untrackedPaths -contains 'libraries/engine/src/internal/scratch_int/kit_extra.hpp') -and
            ($straySkip.Count -eq 1 -and $straySkip[0].reason -eq 'header-outside-include-or-internal')) 'Option A status --json mismatch'
    $null = Invoke-Check @('status', '-C', $project, '--sync', '--yes')
    $regFiles = @((Metadata).files)
    $muHReg = $regFiles | Where-Object { $_.path -eq 'libraries/engine/src/internal/manual_util.hpp' } | Select-Object -First 1
    $muCReg = $regFiles | Where-Object { $_.path -eq 'libraries/engine/src/internal/manual_util.cpp' } | Select-Object -First 1
    $keHReg = $regFiles | Where-Object { $_.path -eq 'libraries/engine/src/internal/scratch_int/kit_extra.hpp' } | Select-Object -First 1
    $strayReg = $regFiles | Where-Object { $_.path -eq 'libraries/engine/src/stray.hpp' }
    Assert (($null -ne $muHReg -and $muHReg.visibility -eq 'internal' -and -not $muHReg.kit) -and
            ($null -ne $muCReg -and $muCReg.visibility -eq 'internal' -and -not $muCReg.kit) -and
            ($null -ne $keHReg -and $keHReg.visibility -eq 'internal' -and $keHReg.kit -eq 'scratch_int') -and
            (-not $strayReg)) 'Option A status --sync registration mismatch'
    $null = Invoke-Check @('build', $project, '-t', 'engine')
    Remove-Item -Force -LiteralPath $manH, $manC, $kitH, $strayH
    $null = Invoke-Check @('status', '-C', $project, '--sync', '--yes')
    $null = Invoke-Check @('remove', 'kit', 'scratch_int', '-C', $project, '--yes')

    $null = Invoke-Check @('edit', 'target', 'sample', '-C', $project, '--links', 'engine', '--warnings-as-errors', 'false', '--yes')
    $null = Invoke-Check @('remove', 'target', 'hdrlib', '-C', $project, '--yes')

    # Focused UML tree (--target / --file) and overflow dump prompt.
    $focused = Invoke-Check @('tree', $project, '--target', 'engine')
    Assert ($focused.Out -match 'Focus: target: engine') 'tree --target focus header missing'
    $fileTree = Invoke-Check @('tree', $project, '--file', 'main.cpp')
    Assert ($fileTree.Out -match '<<FILE>> apps/sample/src/main\.cpp') 'tree --file box missing'
    $null = Invoke-Check @('tree', $project, '--target', 'engine', '--max-lines', '5') -Directory $work -InputText "2`n`n"
    Assert (Test-Path -LiteralPath (Join-Path $work 'engine-depmap.txt')) 'tree overflow default dump missing'

    # Template lifecycle (.tpp/.inl, persistent template kits, class conversion),
    # conditional/string macros, --define-scope, version header, and header-guard --migrate.
    $null = Invoke-Check @('add', 'kit', 'algos', '-C', $project, '--target', 'engine', '--visibility', 'public', '--template', '--yes')
    $null = Invoke-Check @('edit', 'kit', 'algos', '-C', $project, '--no-template', '--yes')
    $null = Invoke-Check @('edit', 'kit', 'algos', '-C', $project, '--template', '--yes')
    $null = Invoke-Check @('add', 'class', 'RingBuf', '-C', $project, '--kit', 'algos', '--template-params', 'typename T, int N', '--split-template', '--yes')
    Assert ((Test-Path -LiteralPath (Join-Path $project 'libraries\engine\include\sample\algos\ring_buf.hpp')) -and
            (Test-Path -LiteralPath (Join-Path $project 'libraries\engine\include\sample\algos\ring_buf.tpp'))) 'split template class missing .hpp/.tpp'
    $null = Invoke-Check @('add', 'file', 'helper.inl', '-C', $project, '--kit', 'algos', '--yes')
    $null = Invoke-Check @('edit', 'class', 'RingBuf', '-C', $project, '--no-template', '--yes')
    Assert ((Test-Path -LiteralPath (Join-Path $project 'libraries\engine\src\algos\ring_buf.cpp')) -and
            -not (Test-Path -LiteralPath (Join-Path $project 'libraries\engine\include\sample\algos\ring_buf.tpp'))) 'template -> non-template conversion failed'
    $null = Invoke-Check @('edit', 'class', 'RingBuf', '-C', $project, '--template', '--template-params', 'typename Item', '--yes')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'libraries\engine\src\algos\ring_buf.cpp'))) 'non-template -> template conversion failed'
    $null = Invoke-Check @('edit', 'target', 'engine', '-C', $project, '--add-define', 'win:E2E_WIN=1,debug:E2E_DBG=1,PUBLIC:E2E_LABEL="ok"', '--yes')
    $null = Invoke-Check @('edit', 'target', 'engine', '-C', $project, '--define-scope', 'win:E2E_WIN=PUBLIC', '--yes')
    Check-Unchanged @('edit', 'target', 'engine', '-C', $project, '--add-define', 'bogus:BAD=1', '--yes') 'Unsupported compile macro prefix|Invalid target define'
    Check-Unchanged @('edit', 'target', 'engine', '-C', $project, '--add-define', 'BAD_STR="unterminated', '--yes') 'Unclosed double quote|Invalid target define'
    Check-Unchanged @('edit', 'target', 'engine', '-C', $project, '--define-scope', 'NO_SUCH=PUBLIC', '--yes') 'Define not found'
    $null = Invoke-Check @('set', 'header-guard', 'pragma', '--migrate', '-C', $project)
    Assert (([IO.File]::ReadAllText((Join-Path $project 'libraries\engine\include\sample\algos\ring_buf.hpp'))) -match '#pragma once') 'migrate to pragma failed'
    $null = Invoke-Check @('set', 'header-guard', 'guard', '--migrate', '-C', $project)
    Assert (([IO.File]::ReadAllText((Join-Path $project 'libraries\engine\include\sample\algos\ring_buf.hpp'))) -match '#ifndef CMINT_LIBRARIES_ENGINE_INCLUDE_SAMPLE_ALGOS_RING_BUF_HPP_INCLUDED') 'migrate to guard failed'
    Check-Unchanged @('set', 'version', '1.0.0', '--migrate', '-C', $project) '--migrate is only supported'
    $null = Invoke-Check @('build', $project)
    $null = Invoke-Check @('edit', 'target', 'engine', '-C', $project, '--remove-define', 'win:E2E_WIN,debug:E2E_DBG,E2E_LABEL', '--yes')
    $null = Invoke-Check @('remove', 'class', 'RingBuf', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'file', 'libraries/engine/include/sample/algos/helper.inl', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'kit', 'algos', '-C', $project, '--yes')

    # Real local/prebuilt vendor libraries (SHARED DLL+LIB, STATIC LIB, INTERFACE, CMAKE) + real vcpkg coexistence
    # + exhaustive option/boundary/error checks + real build/run/install + eject standalone build/run.
    $vendorFixtures = Join-Path $PSScriptRoot 'fixtures\vendor'
    $vendorBuildRoot = Join-Path $work 'prebuilt-vendors'
    $null = Invoke-Check @('-S', (Join-Path $vendorFixtures 'shared_math'), '-B', (Join-Path $vendorBuildRoot 'shared_math'), '-G', 'Ninja', '-DCMAKE_CXX_COMPILER=cl', '-DCMAKE_BUILD_TYPE=Release') -Executable $cmakeExe
    $null = Invoke-Check @('--build', (Join-Path $vendorBuildRoot 'shared_math'), '--parallel') -Executable $cmakeExe
    $null = Invoke-Check @('-S', (Join-Path $vendorFixtures 'static_util'), '-B', (Join-Path $vendorBuildRoot 'static_util'), '-G', 'Ninja', '-DCMAKE_CXX_COMPILER=cl', '-DCMAKE_BUILD_TYPE=Release') -Executable $cmakeExe
    $null = Invoke-Check @('--build', (Join-Path $vendorBuildRoot 'static_util'), '--parallel') -Executable $cmakeExe
    $sharedLib = Join-Path $vendorBuildRoot 'shared_math\shared_math.lib'
    $sharedDll = Join-Path $vendorBuildRoot 'shared_math\shared_math.dll'
    $staticLib = Join-Path $vendorBuildRoot 'static_util\static_util.lib'
    Assert ((Test-Path -LiteralPath $sharedLib) -and (Test-Path -LiteralPath $sharedDll) -and (Test-Path -LiteralPath $staticLib)) 'Prebuilt Windows vendor binaries missing'

    # Negative & boundary checks for vendor.
    $null = Invoke-Check @('vendor')
    $null = Invoke-Check @('vendor', 'list', '-C', $project)
    $null = Invoke-Check @('vendor', 'list', '-C', $project, '--json')
    Check-Unchanged @('vendor', 'add', 'BAD_NAME', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--yes') 'Invalid vendor name'
    Check-Unchanged @('vendor', 'add', 'badtgt', '-C', $project, '--type', 'INTERFACE', '--cmake-target', 'bad target!', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--yes') 'Invalid CMake target'
    Check-Unchanged @('vendor', 'add', 'badif', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--lib', $staticLib, '--yes') 'INTERFACE vendor cannot specify'
    Check-Unchanged @('vendor', 'add', 'badst', '-C', $project, '--type', 'STATIC', '--lib', $staticLib, '--dll', $sharedDll, '--yes') 'STATIC vendor cannot specify'
    Check-Unchanged @('vendor', 'add', 'badcm', '-C', $project, '--type', 'CMAKE', '--source-dir', (Join-Path $vendorFixtures 'cmake_sub'), '--lib', $staticLib, '--yes') 'CMAKE vendor cannot specify'
    Check-Unchanged @('vendor', 'add', 'badsh', '-C', $project, '--type', 'SHARED', '--source-dir', (Join-Path $vendorFixtures 'cmake_sub'), '--lib', $sharedLib, '--yes') 'SHARED vendor cannot specify'
    Check-Unchanged @('vendor', 'add', 'nolibs', '-C', $project, '--type', 'STATIC', '--include', (Join-Path $vendorFixtures 'static_util\include'), '--yes') 'required for STATIC'
    Check-Unchanged @('vendor', 'add', 'nosh', '-C', $project, '--type', 'SHARED', '--include', (Join-Path $vendorFixtures 'shared_math\include'), '--yes') 'required for SHARED'
    Check-Unchanged @('vendor', 'add', 'badpath', '-C', $project, '--type', 'INTERFACE', '--include', 'bad;rm', '--yes') 'Invalid characters in vendor path'
    Check-Unchanged @('vendor', 'add', 'missingcopy', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $work 'does-not-exist'), '--copy', '--yes') 'does not exist'
    Check-Unchanged @('vendor', 'add', 'badowner', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--copy', '--target', 'no-such-target', '--yes') 'Unknown target'
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'third_party\badowner'))) 'failed vendor add leaked third_party files'
    Check-Unchanged @('vendor', 'add', 'badkit', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--kit', 'no-such-kit', '--yes') 'Unknown kit'
    Check-Unchanged @('vendor', 'remove', 'absent', '-C', $project, '--yes') 'No vendored libraries'

    Check-Unchanged @('vendor', 'add', 'shared_math', '-C', $project, '--type', 'SHARED', '--include', (Join-Path $vendorFixtures 'shared_math\include'),
        '--lib', "win:$sharedLib", '--dll', "win:$sharedDll", '--copy', '--target', 'sample', '--yes', '--dry-run')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'third_party\shared_math'))) 'vendor add --dry-run copied files'

    $null = Invoke-Check @('vendor', 'add', 'shared_math', '-C', $project, '--type', 'SHARED',
        '--include', (Join-Path $vendorFixtures 'shared_math\include'),
        '--lib', "win:$sharedLib", '--dll', "win:$sharedDll",
        '--defines', 'VENDOR_SHARED_ENABLED=1', '--copy', '--target', 'engine', '--scope', 'PUBLIC', '--yes', '--json')
    Check-Unchanged @('vendor', 'add', 'shared_math', '-C', $project, '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--yes') 'already exists'
    $null = Invoke-Check @('vendor', 'add', 'static_util', '-C', $project, '--type', 'STATIC',
        '--include', (Join-Path $vendorFixtures 'static_util\include'),
        '--lib', "win:$staticLib", '--copy', '--target', 'sample', '--scope', 'PRIVATE', '--yes')
    $hdrIncPath = (Join-Path $vendorFixtures 'hdr_sdk\include') -replace '\\', '/'
    $null = Invoke-Check @('vendor', 'add', '-C', $project) -InputText "hdr_sdk`n3`n`n$hdrIncPath`n`ny`ntarget:sample`nPRIVATE`n"
    $null = Invoke-Check @('vendor', 'add', 'cmake_sub', '-C', $project, '--type', 'CMAKE',
        '--source-dir', (Join-Path $vendorFixtures 'cmake_sub'), '--cmake-target', 'cmake_sub::cmake_sub',
        '--copy', '--target', 'sample', '--yes')

    $vlist = Invoke-Check @('vendor', 'list', '-C', $project, '--filter', 'shared', '--page', '1', '--page-size', '10')
    Assert ($vlist.Out -match 'shared_math \[SHARED\] -> vendor::shared_math') 'vendor list missing shared_math'
    $null = Invoke-Check @('vendor', 'list', '-C', $project, '--target', 'sample', '--all')
    $null = Invoke-Check @('vendor', 'list', '-C', $project, '--json')
    Check-Unchanged @('vendor', 'edit', 'shared_math', '-C', $project, '--yes') 'Supply edit flags'
    Check-Unchanged @('vendor', 'edit', 'shared_math', '-C', $project) 'Cancelled' "cancel`n"
    $null = Invoke-Check @('vendor', 'edit', 'static_util', '-C', $project, '--cmake-target', 'custom::static_util', '--defines', 'VENDOR_STATIC_ON=1', '--scope', 'PRIVATE', '--yes')
    $null = Invoke-Check @('vendor', 'edit', 'hdr_sdk', '-C', $project, '--add-target', 'engine', '--remove-target', 'engine', '--yes')
    $null = Invoke-Check @('vendor', 'edit', 'shared_math', '-C', $project) -InputText "edit-visibility`nengine`nPUBLIC`nsave`n"

    $null = Invoke-Check @('deps', 'add', 'nlohmann-json', '-C', $project, '--target', 'sample', '--scope', 'PRIVATE', '--yes')
    $sampleMain = Join-Path $project 'apps\sample\src\main.cpp'
    $savedSampleMain = [IO.File]::ReadAllText($sampleMain)
    Write-Fixture $sampleMain @"
#include <iostream>
#include <nlohmann/json.hpp>
#include <sample/version.hpp>
#include <shared_math.hpp>
#include <static_util.hpp>
#include <hdr_sdk.hpp>
#include <cmake_sub.hpp>
#if !defined(VENDOR_SHARED_ENABLED) || !defined(VENDOR_STATIC_ON)
#error "Vendor defines not propagated"
#endif
int main() {
    const int total = vendor_math::add_scaled(2, 3) + vendor_static::triple(4) + vendor_hdr::magic_offset() + vendor_sub::square(5);
    nlohmann::json payload = {{"total", total}, {"ver", sample::version_string}};
    std::cout << payload.dump() << "\n";
    return total == 94 ? 0 : 2;
}
"@
    $null = Invoke-Check @('build', $project)
    $vrun = Invoke-Check @('run', '-C', $project, 'sample')
    Assert ($vrun.Out -match '"total":94') "Real vendor + vcpkg executable produced wrong output: $($vrun.Out)"
    $vendorSdkOut = Join-Path $work 'vendor-sdk-out'
    $null = Invoke-Check @('install', '-C', $project, '--prefix', $vendorSdkOut)
    Assert (Test-Path -LiteralPath (Join-Path $vendorSdkOut 'bin\shared_math.dll')) 'install missed vendor DLL in bin/'
    $installedOut = & (Join-Path $vendorSdkOut 'bin\sample.exe')
    Assert (($installedOut -join "`n") -match '"total":94') 'Installed executable failed to load vendored DLL'

    $ejectProject = Join-Path $work 'eject-vendor-check'
    Copy-Item -Recurse -Force -LiteralPath $project -Destination $ejectProject
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $ejectProject 'build'), (Join-Path $ejectProject 'compile_commands.json')
    $ejectDry = Invoke-Check @('eject', '-C', $ejectProject, '--dry-run')
    Assert ($ejectDry.Out -match 'irreversible|cannot be undone') 'eject --dry-run missed irreversibility notice'
    Assert (Test-Path -LiteralPath (Join-Path $ejectProject '.cmint')) 'eject --dry-run removed .cmint'
    $ejectRun = Invoke-Check @('eject', '-C', $ejectProject, '--yes')
    Assert ($ejectRun.Out -match 'permanently detached|cannot be undone') 'eject missed irreversibility notice'
    Assert ((-not (Test-Path -LiteralPath (Join-Path $ejectProject '.cmint'))) -and
            (Test-Path -LiteralPath (Join-Path $ejectProject 'cmake\Vendors.cmake'))) 'eject did not relocate Vendors.cmake'
    $ejectedGi = [IO.File]::ReadAllText((Join-Path $ejectProject '.gitignore'))
    Assert (($ejectedGi -notmatch '/\.cmint/history/') -and ($ejectedGi -match '/\.serena/')) 'eject .gitignore mismatch'
    $null = Invoke-Check @('--preset', 'local') -Executable $cmakeExe -Directory $ejectProject
    $null = Invoke-Check @('--build', '--preset', 'local', '--parallel') -Executable $cmakeExe -Directory $ejectProject
    $ejectedOut = & (Join-Path $ejectProject 'build\local\bin\sample.exe')
    Assert (($ejectedOut -join "`n") -match '"total":94') 'Ejected standalone executable failed'

    Write-Fixture $sampleMain $savedSampleMain
    $null = Invoke-Check @('deps', 'remove', 'nlohmann-json', '-C', $project, '--yes')
    $null = Invoke-Check @('set', $project, 'vcpkg', 'false')
    Check-Unchanged @('vendor', 'remove', 'shared_math', '-C', $project, '--delete-files', '--yes', '--dry-run')
    Assert (Test-Path -LiteralPath (Join-Path $project 'third_party\shared_math')) 'vendor remove --dry-run deleted files'
    $null = Invoke-Check @('vendor', 'remove', 'hdr_sdk', '-C', $project, '--keep-files', '--yes')
    Assert (Test-Path -LiteralPath (Join-Path $project 'third_party\hdr_sdk')) 'vendor remove --keep-files deleted files'
    Remove-Item -Recurse -Force (Join-Path $project 'third_party\hdr_sdk')
    $null = Invoke-Check @('vendor', 'remove', 'shared_math', '-C', $project, '--delete-files', '--yes')
    $null = Invoke-Check @('vendor', 'remove', 'static_util', '-C', $project, '--delete-files', '--yes')
    $null = Invoke-Check @('vendor', 'remove', 'cmake_sub', '-C', $project, '--delete-files', '--yes')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project 'third_party\shared_math'))) 'vendor remove --delete-files left files'
    $null = Invoke-Check @('build', $project)

    # Real installed SDK roundtrip via 'vendor --type PREFIX', runtime assets, PCH, Unity Build,
    # GUI subsystem, exceptions/rtti, test templates, ci init, doctor --check-update, upgrade --dry-run.
    $sdkSrcProject = Join-Path $work 'math-sdk-producer'
    $sdkInstallDir = Join-Path $work 'installed-math-sdk'
    $null = Invoke-Check @('new', $sdkSrcProject, '--name', 'math_sdk', '--layout', 'library', '--yes', '--no-local')
    $null = Invoke-Check @('local', $sdkSrcProject, '--yes', '--build-type', 'Release')
    $null = Invoke-Check @('install', '-C', $sdkSrcProject, '--prefix', $sdkInstallDir)

    New-Item -ItemType Directory -Force -Path (Join-Path $project 'assets'), (Join-Path $project 'configs') | Out-Null
    Write-Fixture (Join-Path $project 'assets\hello.txt') 'ASSET_OK_42'
    Write-Fixture (Join-Path $project 'configs\app.cfg') 'MODE=PROD'
    $null = Invoke-Check @('vendor', 'add', 'math_sdk', '-C', $project, '--type', 'PREFIX', '--prefix', $sdkInstallDir,
        '--package', 'math_sdk', '--mode', 'CONFIG', '--cmake-target', 'math_sdk::core', '--copy', '--target', 'sample', '--scope', 'PRIVATE', '--yes')
    Check-Unchanged @('vendor', 'add', 'badpfx', '-C', $project, '--type', 'PREFIX', '--prefix', $sdkInstallDir, '--lib', $staticLib, '--yes') 'PREFIX vendor cannot specify'

    $null = Invoke-Check @('edit', 'target', 'sample', '-C', $project, '--pch', '<vector>,<string>', '--unity-build', 'true',
        '--compile-options', 'msvc:/wd4100', '--assets', 'assets,configs/app.cfg:configs/app.cfg', '--yes')
    Check-Unchanged @('edit', 'target', 'sample', '-C', $project, '--remove-asset', 'no-such-asset', '--yes') 'Asset not found'
    Check-Unchanged @('edit', 'target', 'sample', '-C', $project, '--assets', '../escape', '--yes') 'project-relative'
    Check-Unchanged @('edit', 'target', 'engine', '-C', $project, '--gui', 'true', '--yes') 'Only EXECUTABLE targets can enable gui'
    $null = Invoke-Check @('edit', 'target', 'engine', '-C', $project, '--exceptions', 'false', '--rtti', 'false', '--yes')

    # Choice X composition: second workspace SHARED project (also with libraries/core) via 'vendor add --type CMAKE'.
    $subWs = Join-Path $work 'subws-producer'
    $null = Invoke-Check @('new', $subWs, '--name', 'subws', '--layout', 'workspace', '--library-type', 'SHARED', '--yes', '--no-local')
    $null = Invoke-Check @('vendor', 'add', 'subws', '-C', $project, '--type', 'CMAKE', '--source-dir', $subWs,
        '--cmake-target', 'subws::core', '--copy', '--target', 'sample', '--scope', 'PRIVATE', '--yes')

    Write-Fixture $sampleMain @"
#include <fstream>
#include <iostream>
#include <string>
#include <math_sdk/core_lib.hxx>
#include <subws/core_lib.hxx>
int main(int, char** argv) {
    const std::string exe(argv[0]);
    const auto slash = exe.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? "." : exe.substr(0, slash);
    std::ifstream a(dir + "/assets/hello.txt"), c(dir + "/configs/app.cfg");
    std::string av, cv;
    std::getline(a, av); std::getline(c, cv);
    std::cout << math_sdk::greeting() << "|" << subws::greeting() << "|" << av << "|" << cv << "\n";
    return (av == "ASSET_OK_42" && cv == "MODE=PROD") ? 0 : 3;
}
"@
    $null = Invoke-Check @('build', $project)
    $arun = Invoke-Check @('run', '-C', $project, 'sample')
    Assert ($arun.Out -match 'Hello from subws!\|ASSET_OK_42\|MODE=PROD') "PREFIX SDK + Choice X CMAKE workspace + runtime assets run failed: $($arun.Out)"
    $assetsSdkOut = Join-Path $work 'assets-sdk-out'
    $null = Invoke-Check @('install', '-C', $project, '--prefix', $assetsSdkOut)
    Assert ((Test-Path -LiteralPath (Join-Path $assetsSdkOut 'bin\assets\hello.txt')) -and
            (Test-Path -LiteralPath (Join-Path $assetsSdkOut 'bin\configs\app.cfg'))) 'install missed runtime assets'

    $null = Invoke-Check @('add', 'test', 'catch-tpl', '-C', $project, '--target', 'engine', '--type', 'unit', '--framework', 'catch2', '--yes')
    $null = Invoke-Check @('add', 'test', 'gtest-tpl', '-C', $project, '--target', 'engine', '--type', 'unit', '--framework', 'gtest', '--yes')
    $null = Invoke-Check @('remove', 'test', 'catch-tpl', '-C', $project, '--yes')
    $null = Invoke-Check @('remove', 'test', 'gtest-tpl', '-C', $project, '--yes')

    $null = Invoke-Check @('ci')
    $null = Invoke-Check @('ci', 'init', '-C', $project, '--platforms', 'ubuntu,windows', '--format-check', '--install-check', '--dry-run', '--yes')
    Assert (-not (Test-Path -LiteralPath (Join-Path $project '.github\workflows\ci.yml'))) 'ci init --dry-run wrote file'
    $null = Invoke-Check @('ci', 'init', '-C', $project) -InputText "ubuntu,windows`nn`ny`n`n"
    Assert (Test-Path -LiteralPath (Join-Path $project '.github\workflows\ci.yml')) 'interactive ci init failed'
    Check-Unchanged @('ci', 'init', '-C', $project, '--yes') 'Workflow already exists'
    $null = Invoke-Check @('ci', 'init', '-C', $project, '--platforms', 'ubuntu,macos,windows', '--format-check', '--install-check', '--force', '--yes', '--json')
    $syncJson = Invoke-Check @('status', '-C', $project, '--sync', '--dry-run', '--yes', '--json')
    Assert ($syncJson.Out -match '"command":\s*"status"') "status --sync --json output mismatch: $($syncJson.Out)"
    $null = Invoke-Check @('doctor', '--check-update')
    $upgCheck = Invoke-Check @('upgrade', '--version', '1.1.0', '--check', '--json')
    Assert ($upgCheck.Out -match '"targetVersion":\s*"1\.1\.0"') "upgrade --check --json output mismatch: $($upgCheck.Out)"
    $null = Invoke-Check @('upgrade', '--version', '1.1.0', '--dry-run', '--yes', '--json')
    Check-Unchanged @('upgrade', '--version', 'invalid-ver', '--dry-run', '--yes') 'Invalid version format'
    $psParseErrors = $null
    $installPs1Path = Join-Path $Repository 'scripts\install.ps1'
    [void][System.Management.Automation.Language.Parser]::ParseFile($installPs1Path, [ref]$null, [ref]$psParseErrors)
    Assert ($psParseErrors.Count -eq 0) "install.ps1 syntax error: $($psParseErrors | Out-String)"

    # Functional end-to-end execution of scripts/install.ps1 (fresh install + locked running-binary self-upgrade).
    $instWork = Join-Path $work 'installer-e2e'
    $instPkgBin = Join-Path $instWork 'pkg\bin'
    $instFeed = Join-Path $instWork 'feed'
    $instDest = Join-Path $instWork 'dest'
    [void][System.IO.Directory]::CreateDirectory($instPkgBin)
    [void][System.IO.Directory]::CreateDirectory($instFeed)
    [void][System.IO.Directory]::CreateDirectory($instDest)
    Copy-Item -LiteralPath $cli -Destination (Join-Path $instPkgBin 'cmint.exe')
    $instPlat = if ($isArm64) { 'windows-arm64' } else { 'windows-x86_64' }
    $instZip = "cmint-9.9.9-$instPlat.zip"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::CreateFromDirectory((Join-Path $instWork 'pkg'), (Join-Path $instFeed $instZip))
    $instHash = (Get-FileHash -LiteralPath (Join-Path $instFeed $instZip) -Algorithm SHA256).Hash.ToLowerInvariant()
    [System.IO.File]::WriteAllText((Join-Path $instFeed 'SHA256SUMS.txt'), "$instHash  $instZip`n")
    $instFeedUri = ([System.Uri]$instFeed).AbsoluteUri.TrimEnd('/')

    $prevBase = $env:CMINT_BASE_URL; $prevVer = $env:CMINT_VERSION; $prevDir = $env:CMINT_INSTALL_DIR; $prevNoPath = $env:CMINT_NO_MODIFY_PATH
    try {
        $env:CMINT_BASE_URL = $instFeedUri
        $env:CMINT_VERSION = '9.9.9'
        $env:CMINT_INSTALL_DIR = $instDest
        $env:CMINT_NO_MODIFY_PATH = '1'
        & pwsh -NoProfile -Command "& ([scriptblock]::Create([System.IO.File]::ReadAllText('$installPs1Path')))" | Out-Null
        Assert ($LASTEXITCODE -eq 0) "install.ps1 fresh install failed with exit code $LASTEXITCODE"

        $psi = [System.Diagnostics.ProcessStartInfo]::new((Join-Path $instDest 'cmint.exe'))
        $psi.Arguments = "new `"$(Join-Path $instWork 'live-hold')`" --no-local"
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $liveProc = [System.Diagnostics.Process]::Start($psi)
        try {
            Start-Sleep -Milliseconds 300
            & pwsh -NoProfile -Command "& ([scriptblock]::Create([System.IO.File]::ReadAllText('$installPs1Path')))" | Out-Null
            Assert ($LASTEXITCODE -eq 0) "install.ps1 live running-binary self-upgrade failed with exit code $LASTEXITCODE"
        } finally {
            try { if (-not $liveProc.HasExited) { $liveProc.Kill() }; $liveProc.WaitForExit() } catch {}
            $liveProc.Dispose()
        }
    } finally {
        $env:CMINT_BASE_URL = $prevBase; $env:CMINT_VERSION = $prevVer; $env:CMINT_INSTALL_DIR = $prevDir; $env:CMINT_NO_MODIFY_PATH = $prevNoPath
    }

    # Config upgrade (`cmint refresh`): dry-run, legacy migration, custom preservation, and --force reset.
    $legacyTidy = @'
Checks: >-
  -*,
  clang-analyzer-*,
  bugprone-*,
  -bugprone-exception-escape,
  performance-*,
  portability-*,
  modernize-use-nullptr,
  modernize-use-override,
  modernize-use-equals-default,
  readability-braces-around-statements
WarningsAsErrors: ''
HeaderFilterRegex: '.*'
FormatStyle: file
CheckOptions:
  readability-braces-around-statements.ShortStatementLines: '0'
'@ + "`n"
    $tidyPath = Join-Path $project '.clang-tidy'
    Write-Fixture $tidyPath $legacyTidy
    $null = Invoke-Check @('refresh', $project, '--dry-run', '--json')
    Assert ([IO.File]::ReadAllText($tidyPath) -notmatch 'bugprone-easily-swappable-parameters') 'refresh --dry-run modified .clang-tidy'
    $null = Invoke-Check @('refresh', $project)
    Assert ([IO.File]::ReadAllText($tidyPath) -match '-bugprone-easily-swappable-parameters') 'refresh did not migrate legacy .clang-tidy'
    [IO.File]::AppendAllText($tidyPath, "# custom e2e lint note`n")
    $refKeep = Invoke-Check @('refresh', '-C', $project, '--json')
    Assert ([IO.File]::ReadAllText($tidyPath) -match '# custom e2e lint note') 'refresh overwrote custom .clang-tidy'
    Assert ($refKeep.Out -match '"keptCustomConfigs"[^\]]*\.clang-tidy') "refresh --json missed keptCustomConfigs: $($refKeep.Out)"
    $null = Invoke-Check @('refresh', '-C', $project, '--force', '--yes', '--json')
    $tidyForce = [IO.File]::ReadAllText($tidyPath)
    Assert ($tidyForce -notmatch '# custom e2e lint note' -and $tidyForce -match '-bugprone-easily-swappable-parameters') 'refresh --force did not reset .clang-tidy'

    # Undo/Redo audit trail (including .gitignore entries, list, conflict + --force, and vendor copy/delete files).
    $projGi = [IO.File]::ReadAllText((Join-Path $project '.gitignore'))
    Assert (($projGi -match '/\.cmint/history/') -and ($projGi -match '/\.serena/')) '.gitignore missing history or serena entries'
    $null = Invoke-Check @('undo', '--list', '-C', $project)
    $histJson = Invoke-Check @('undo', '--list', '--json', '-C', $project)
    Assert ($histJson.Out -match '"maxEntries":\s*10') 'undo --list --json missing maxEntries: 10'
    $null = Invoke-Check @('redo', '--list', '--json', '-C', $project)
    $null = Invoke-Check @('vendor', 'add', 'undo_hdr', '--type', 'INTERFACE', '--include', (Join-Path $vendorFixtures 'hdr_sdk\include'), '--copy', '--target', 'sample', '-C', $project, '--yes')
    $undoHdrDir = Join-Path $project 'third_party\undo_hdr'
    Assert (Test-Path -LiteralPath $undoHdrDir) 'vendor add --copy missing third_party\undo_hdr'
    $null = Invoke-Check @('undo', '-C', $project)
    Assert (-not (Test-Path -LiteralPath $undoHdrDir)) 'undo of vendor add --copy left third_party\undo_hdr'
    $null = Invoke-Check @('redo', '-C', $project)
    Assert (Test-Path -LiteralPath $undoHdrDir) 'redo of vendor add --copy missed third_party\undo_hdr'
    $null = Invoke-Check @('vendor', 'remove', 'undo_hdr', '--delete-files', '-C', $project, '--yes')
    Assert (-not (Test-Path -LiteralPath $undoHdrDir)) 'vendor remove --delete-files left third_party\undo_hdr'
    $null = Invoke-Check @('undo', '-C', $project)
    Assert (Test-Path -LiteralPath $undoHdrDir) 'undo of vendor remove --delete-files failed to restore files'
    $null = Invoke-Check @('redo', '--force', '-C', $project)
    Assert (-not (Test-Path -LiteralPath $undoHdrDir)) 'redo --force left third_party\undo_hdr'

    Write-Fixture $sampleMain $savedSampleMain
    $null = Invoke-Check @('edit', 'target', 'sample', '-C', $project, '--pch', '-', '--unity-build', 'false', '--compile-options', '-', '--assets', '-', '--yes')
    $null = Invoke-Check @('edit', 'target', 'engine', '-C', $project, '--exceptions', 'true', '--rtti', 'true', '--yes')
    $null = Invoke-Check @('vendor', 'remove', 'math_sdk', '-C', $project, '--delete-files', '--yes')
    $null = Invoke-Check @('vendor', 'remove', 'subws', '-C', $project, '--delete-files', '--yes')
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $project 'assets'), (Join-Path $project 'configs'), (Join-Path $project '.github')
    $null = Invoke-Check @('build', $project)

    foreach ($leaf in $leafCommands) {
        if ($leaf -eq 'format' -and -not $hasClangFormat) { continue }
        if ($leaf -eq 'lint' -and -not $hasClangTidy) { continue }
        $covered = @($records | Where-Object {
            $invocation = $_.arguments -join ' '
            $_.executable -eq $cli -and $_.exit -eq 0 -and
                $_.arguments -notcontains '--help' -and
                ($invocation -eq $leaf -or $invocation.StartsWith($leaf + ' '))
        })
        Assert ($covered.Count -gt 0) "Missing successful command scenario: $leaf"
    }
    $completed = $true
    Write-Host "COMPLETE: $($records.Count) process checks; $script:assertions assertions."
} catch {
    $failure = $_.Exception.Message
    throw
} finally {
    try {
        [ordered]@{ passed = $completed; failure = $failure; fixture = $work; checks = $records.Count
            assertions = $script:assertions; results = @($records.ToArray()) } |
            ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $Report -Encoding utf8
    } finally {
        for ($attempt = 1; $attempt -le 5; $attempt++) {
            if (-not (Test-Path -LiteralPath $work)) { break }
            Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
            if (Test-Path -LiteralPath $work) { Start-Sleep -Milliseconds 300 }
        }
        if (Test-Path -LiteralPath $work) { throw "Fixture cleanup failed: $work" }
        Write-Host "Temporary project removed. Report: $Report"
    }
}
