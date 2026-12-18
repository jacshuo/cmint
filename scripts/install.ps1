$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Resolve-CmintLatestVersion {
    param([Parameter(Mandatory = $true)][string]$Repo)

    $latestPage = "https://github.com/$Repo/releases/latest"
    try {
        $req = [System.Net.HttpWebRequest]::Create($latestPage)
        $req.Method = 'HEAD'
        $req.AllowAutoRedirect = $true
        $req.Timeout = 15000
        $req.UserAgent = 'cmint-installer'
        $resp = $req.GetResponse()
        try {
            $finalPath = $resp.ResponseUri.AbsolutePath
            if ($finalPath -match '/releases/tag/v([0-9]+\.[0-9]+\.[0-9]+)$') {
                return $Matches[1]
            }
        } finally {
            $resp.Close()
        }
    } catch {
        # Fall back to GitHub REST API below if redirect probing is blocked.
    }

    $release = Invoke-RestMethod -TimeoutSec 20 -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers @{ 'User-Agent' = 'cmint-installer' }
    if (-not $release -or -not $release.tag_name) {
        throw "Could not resolve latest release from $latestPage"
    }
    return ([string]$release.tag_name).TrimStart('v')
}

function Get-CmintWindowsPlatform {
    $arch = $null
    try {
        # HKLM Session Manager\Environment stores the native kernel architecture (e.g. ARM64),
        # even when invoked from an x64-emulated PowerShell session on Windows 11 ARM64.
        $regEnv = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' -Name 'PROCESSOR_ARCHITECTURE' -ErrorAction Stop
        if ($regEnv -and $regEnv.PROCESSOR_ARCHITECTURE) {
            $arch = [string]$regEnv.PROCESSOR_ARCHITECTURE
        }
    } catch {}
    if (-not $arch) { $arch = $env:PROCESSOR_ARCHITEW6432 }
    if (-not $arch) { $arch = $env:PROCESSOR_ARCHITECTURE }
    if (-not $arch) { throw 'Could not detect Windows CPU architecture' }
    switch ($arch.ToUpperInvariant()) {
        'AMD64' { return 'windows-x86_64' }
        'X64'   { return 'windows-x86_64' }
        'ARM64' { return 'windows-arm64' }
        default { throw "Unsupported Windows architecture: $arch" }
    }
}

function Save-CmintAsset {
    param(
        [Parameter(Mandatory = $true)][string]$Uri,
        [Parameter(Mandatory = $true)][string]$Destination
    )

    if ($Uri.StartsWith('file://', [System.StringComparison]::OrdinalIgnoreCase)) {
        $localPath = ([System.Uri]$Uri).LocalPath
        if (-not [System.IO.File]::Exists($localPath)) {
            throw "Local asset not found: $localPath"
        }
        [System.IO.File]::Copy($localPath, $Destination, $true)
        return
    }
    Invoke-WebRequest -TimeoutSec 120 -Uri $Uri -OutFile $Destination -UseBasicParsing
}

function Get-CmintFileSha256 {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)

    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $stream = [System.IO.File]::OpenRead($LiteralPath)
        try {
            $hashBytes = $sha.ComputeHash($stream)
            return ([System.BitConverter]::ToString($hashBytes)).Replace('-', '').ToLowerInvariant()
        } finally {
            $stream.Dispose()
        }
    } finally {
        $sha.Dispose()
    }
}

function Add-CmintUserPath {
    param([Parameter(Mandatory = $true)][string]$InstallDir)

    if ($env:CMINT_NO_MODIFY_PATH -eq '1') { return $false }
    $normTarget = $InstallDir.TrimEnd('\', '/')
    $envKey = $null
    try {
        $envKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
        if (-not $envKey) { return $false }
        $rawPath = [string]$envKey.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $rawEntries = if ($rawPath) { @($rawPath.Split(';') | Where-Object { $_ -ne '' }) } else { @() }
        $alreadyPresent = $false
        foreach ($entry in $rawEntries) {
            $expanded = [Environment]::ExpandEnvironmentVariables($entry).TrimEnd('\', '/')
            if (($entry.TrimEnd('\', '/') -ieq $normTarget) -or ($expanded -ieq $normTarget)) {
                $alreadyPresent = $true
                break
            }
        }
        if (-not $alreadyPresent) {
            $newRawPath = (($rawEntries + $InstallDir) -join ';')
            # Write as ExpandString (REG_EXPAND_SZ) so existing %USERPROFILE% / %SystemRoot% entries stay intact.
            $envKey.SetValue('Path', $newRawPath, [Microsoft.Win32.RegistryValueKind]::ExpandString)
            try {
                Add-Type -Namespace CmintNative -Name Win32 -MemberDefinition '[DllImport("user32.dll", SetLastError=true, CharSet=CharSet.Auto)] public static extern IntPtr SendMessageTimeout(IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam, uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);' -ErrorAction Stop | Out-Null
                $dummy = [UIntPtr]::Zero
                [void][CmintNative.Win32]::SendMessageTimeout([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'Environment', 2, 2000, [ref]$dummy)
            } catch {}
            return $true
        }
        return $false
    } catch {
        Write-Warning "Could not update user PATH in registry: $($_.Exception.Message)"
        return $false
    } finally {
        if ($envKey) { $envKey.Close() }
    }
}

function Install-Cmint {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

    $repo = if ($env:CMINT_REPO) { $env:CMINT_REPO } else { 'jacshuo/cmint' }
    if ($repo -notmatch '^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$') {
        throw "Invalid CMINT_REPO '$repo' (expected owner/repo)"
    }

    if ($env:CMINT_INSTALL_DIR) {
        $rawInstallDir = $env:CMINT_INSTALL_DIR
    } elseif ($env:LOCALAPPDATA) {
        $rawInstallDir = Join-Path $env:LOCALAPPDATA 'cmint\bin'
    } else {
        throw 'LOCALAPPDATA is not set; specify CMINT_INSTALL_DIR explicitly'
    }
    if ($rawInstallDir -eq '~') {
        $homeDir = if ($env:USERPROFILE) { $env:USERPROFILE } else { $env:HOME }
        if (-not $homeDir) { throw 'USERPROFILE/HOME is not set; cannot expand ~' }
        $rawInstallDir = $homeDir
    } elseif ($rawInstallDir -like '~/*' -or $rawInstallDir -like '~\*') {
        $homeDir = if ($env:USERPROFILE) { $env:USERPROFILE } else { $env:HOME }
        if (-not $homeDir) { throw 'USERPROFILE/HOME is not set; cannot expand ~' }
        $rawInstallDir = Join-Path $homeDir ($rawInstallDir.Substring(2))
    }
    $installDir = [System.IO.Path]::GetFullPath($rawInstallDir)
    $rootPath = [System.IO.Path]::GetPathRoot($installDir)
    if ($installDir -ne $rootPath) {
        $installDir = $installDir.TrimEnd('\', '/')
    }

    $requestedVersion = $env:CMINT_VERSION
    $platform = Get-CmintWindowsPlatform

    if ($requestedVersion) {
        $resolvedVersion = $requestedVersion.TrimStart('v')
    } else {
        $resolvedVersion = Resolve-CmintLatestVersion -Repo $repo
    }
    if ($resolvedVersion -notmatch '^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$') {
        throw "Invalid release version '$resolvedVersion' (expected major.minor.patch)"
    }

    $tag = "v$resolvedVersion"
    $archive = "cmint-$resolvedVersion-$platform.zip"
    if ($env:CMINT_BASE_URL) {
        $customBase = $env:CMINT_BASE_URL.TrimEnd('/')
        if ($customBase -notmatch '^(https://|http://(localhost|127\.0\.0\.1)(:[0-9]+)?(/|$)|file:///)') {
            throw "Invalid CMINT_BASE_URL '$customBase'"
        }
        $baseUrl = $customBase
    } else {
        $baseUrl = "https://github.com/$repo/releases/download/$tag"
    }

    $tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("cmint-install-" + [System.Guid]::NewGuid().ToString('N'))
    [void][System.IO.Directory]::CreateDirectory($tempDir)
    $staging = $null

    try {
        $archivePath = Join-Path $tempDir $archive
        $sumsPath = Join-Path $tempDir 'SHA256SUMS.txt'

        Write-Host "Downloading cmint $tag ($platform)..."
        Save-CmintAsset -Uri "$baseUrl/$archive" -Destination $archivePath
        Save-CmintAsset -Uri "$baseUrl/SHA256SUMS.txt" -Destination $sumsPath

        $expected = $null
        foreach ($line in [System.IO.File]::ReadAllLines($sumsPath)) {
            if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$') {
                $entryName = $Matches[2].Trim().TrimStart('*')
                if ($entryName -eq $archive) {
                    $expected = $Matches[1].ToLowerInvariant()
                    break
                }
            }
        }
        if (-not $expected) {
            throw "Checksum entry not found for $archive in SHA256SUMS.txt"
        }

        $actual = Get-CmintFileSha256 -LiteralPath $archivePath
        if ($actual -ne $expected) {
            throw "SHA-256 mismatch for $archive (expected $expected, got $actual)"
        }

        $extractDir = Join-Path $tempDir 'extract'
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [System.IO.Compression.ZipFile]::ExtractToDirectory($archivePath, $extractDir)

        $binarySource = Join-Path $extractDir 'bin\cmint.exe'
        if (-not [System.IO.File]::Exists($binarySource)) {
            throw 'Archive did not contain bin\cmint.exe'
        }

        [void][System.IO.Directory]::CreateDirectory($installDir)
        $binaryDest = Join-Path $installDir 'cmint.exe'

        # Clean up any unlocked backups or stale staged executables from a previous self-upgrade without setting $? = $false.
        try {
            foreach ($oldFile in [System.IO.Directory]::GetFiles($installDir, 'cmint.exe.old*')) {
                try { [System.IO.File]::Delete($oldFile) } catch {}
            }
            foreach ($oldStaged in [System.IO.Directory]::GetFiles($installDir, 'cmint.new.*.exe')) {
                try { [System.IO.File]::Delete($oldStaged) } catch {}
            }
        } catch {}

        # Stage in the same directory so file move stays on the same volume, keeping the .exe suffix so execution succeeds.
        # Windows blocks overwriting a running executable, but allows renaming it.
        $staging = Join-Path $installDir ("cmint.new." + [System.Guid]::NewGuid().ToString('N') + ".exe")
        [System.IO.File]::Copy($binarySource, $staging, $true)
        $global:LASTEXITCODE = 0
        $stagedVer = (& $staging --version 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or -not $stagedVer) {
            throw "Staged binary verification failed before swap (exit code $LASTEXITCODE): $stagedVer"
        }

        $backup = $null
        if ([System.IO.File]::Exists($binaryDest)) {
            $candidate = Join-Path $installDir 'cmint.exe.old'
            if ([System.IO.File]::Exists($candidate)) {
                $candidate = Join-Path $installDir ("cmint.exe.old." + [System.Guid]::NewGuid().ToString('N'))
            }
            [System.IO.File]::Move($binaryDest, $candidate)
            $backup = $candidate
        }

        try {
            [System.IO.File]::Move($staging, $binaryDest)
            $staging = $null
            $global:LASTEXITCODE = 0
            $versionOut = (& $binaryDest --version 2>&1 | Out-String).Trim()
            if ($LASTEXITCODE -ne 0 -or -not $versionOut) {
                throw "Installed binary verification failed (exit code $LASTEXITCODE): $versionOut"
            }
        } catch {
            if ($backup -and [System.IO.File]::Exists($backup)) {
                try {
                    if ([System.IO.File]::Exists($binaryDest)) { [System.IO.File]::Delete($binaryDest) }
                    [System.IO.File]::Move($backup, $binaryDest)
                } catch {}
            }
            throw
        }

        if ($backup) {
            # During `cmint upgrade`, $backup is the still-running parent cmint.exe so Delete throws;
            # catching via .NET leaves PowerShell's $? = $true instead of causing a non-zero exit code.
            try { [System.IO.File]::Delete($backup) } catch {}
        }

        if (Add-CmintUserPath -InstallDir $installDir) {
            Write-Host "Added $installDir to your user PATH."
        }
        $currentEntries = if ($env:Path) { @($env:Path.Split(';') | ForEach-Object { $_.TrimEnd('\', '/') }) } else { @() }
        $hasInSession = $false
        foreach ($ce in $currentEntries) {
            if ($ce -ieq $installDir.TrimEnd('\', '/')) {
                $hasInSession = $true
                break
            }
        }
        if (-not $hasInSession) {
            $env:Path = if ($env:Path) { "$installDir;$env:Path" } else { $installDir }
        }

        Write-Host "Installed $versionOut to $binaryDest"
        Write-Host "Run 'cmint doctor' to inspect your local C++ toolchain."
        $global:LASTEXITCODE = 0
    } finally {
        if ($staging) {
            try {
                if ([System.IO.File]::Exists($staging)) { [System.IO.File]::Delete($staging) }
            } catch {}
        }
        try {
            if ([System.IO.Directory]::Exists($tempDir)) { [System.IO.Directory]::Delete($tempDir, $true) }
        } catch {}
    }
}

Install-Cmint
