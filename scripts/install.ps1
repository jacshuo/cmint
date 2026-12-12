$ErrorActionPreference = 'Stop'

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

    $release = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers @{ 'User-Agent' = 'cmint-installer' }
    if (-not $release -or -not $release.tag_name) {
        throw "Could not resolve latest release from $latestPage"
    }
    return ([string]$release.tag_name).TrimStart('v')
}

function Add-CmintUserPath {
    param([Parameter(Mandatory = $true)][string]$InstallDir)

    $normTarget = $InstallDir.TrimEnd('\', '/')
    $envKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
    if (-not $envKey) { return $false }
    try {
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
            return $true
        }
        return $false
    } finally {
        $envKey.Close()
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
    $installDir = [System.IO.Path]::GetFullPath($rawInstallDir)
    $rootPath = [System.IO.Path]::GetPathRoot($installDir)
    if ($installDir -ne $rootPath) {
        $installDir = $installDir.TrimEnd('\', '/')
    }

    $requestedVersion = $env:CMINT_VERSION

    $arch = $env:PROCESSOR_ARCHITEW6432
    if (-not $arch) { $arch = $env:PROCESSOR_ARCHITECTURE }
    if (-not $arch) { throw 'Could not detect Windows CPU architecture' }
    switch ($arch.ToUpper()) {
        'AMD64' { $platform = 'windows-x86_64' }
        'X64'   { $platform = 'windows-x86_64' }
        'ARM64' { $platform = 'windows-arm64' }
        default { throw "Unsupported Windows architecture: $arch" }
    }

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
    $baseUrl = "https://github.com/$repo/releases/download/$tag"

    $tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("cmint-install-" + [System.Guid]::NewGuid().ToString('N'))
    [void][System.IO.Directory]::CreateDirectory($tempDir)
    $staging = $null

    try {
        $archivePath = Join-Path $tempDir $archive
        $sumsPath = Join-Path $tempDir 'SHA256SUMS.txt'

        Write-Host "Downloading cmint $tag ($platform)..."
        Invoke-WebRequest -Uri "$baseUrl/$archive" -OutFile $archivePath -UseBasicParsing
        Invoke-WebRequest -Uri "$baseUrl/SHA256SUMS.txt" -OutFile $sumsPath -UseBasicParsing

        $expected = $null
        foreach ($line in (Get-Content -LiteralPath $sumsPath)) {
            if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$') {
                $entryName = $Matches[2].Trim().TrimStart('*')
                if ($entryName -eq $archive) {
                    $expected = $Matches[1].ToLower()
                    break
                }
            }
        }
        if (-not $expected) {
            throw "Checksum entry not found for $archive in SHA256SUMS.txt"
        }

        $actual = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLower()
        if ($actual -ne $expected) {
            throw "SHA-256 mismatch for $archive (expected $expected, got $actual)"
        }

        $extractDir = Join-Path $tempDir 'extract'
        Expand-Archive -LiteralPath $archivePath -DestinationPath $extractDir -Force

        $binarySource = Join-Path $extractDir 'bin\cmint.exe'
        if (-not (Test-Path -LiteralPath $binarySource)) {
            throw 'Archive did not contain bin\cmint.exe'
        }

        [void][System.IO.Directory]::CreateDirectory($installDir)
        $binaryDest = Join-Path $installDir 'cmint.exe'

        # Clean up any leftover backups from a previous self-upgrade.
        Get-ChildItem -LiteralPath $installDir -Filter 'cmint.exe.old*' -File -ErrorAction SilentlyContinue |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue }

        # Stage in the same directory so Move-Item stays on the same volume.
        # Windows blocks overwriting a running executable, but allows renaming it.
        $staging = Join-Path $installDir ("cmint.exe.new." + [System.Guid]::NewGuid().ToString('N'))
        Copy-Item -LiteralPath $binarySource -Destination $staging -Force

        $backup = $null
        if (Test-Path -LiteralPath $binaryDest) {
            $candidate = Join-Path $installDir 'cmint.exe.old'
            if (Test-Path -LiteralPath $candidate) {
                $candidate = Join-Path $installDir ("cmint.exe.old." + [System.Guid]::NewGuid().ToString('N'))
            }
            Move-Item -LiteralPath $binaryDest -Destination $candidate -Force
            $backup = $candidate
        }

        try {
            Move-Item -LiteralPath $staging -Destination $binaryDest -Force
            $staging = $null
        } catch {
            if ($backup -and (Test-Path -LiteralPath $backup) -and -not (Test-Path -LiteralPath $binaryDest)) {
                Move-Item -LiteralPath $backup -Destination $binaryDest -Force -ErrorAction SilentlyContinue
            }
            throw
        }

        if ($backup) {
            Remove-Item -LiteralPath $backup -Force -ErrorAction SilentlyContinue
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

        $installedVersion = & $binaryDest --version
        Write-Host "Installed $installedVersion to $binaryDest"
        Write-Host "Run 'cmint doctor' to inspect your local C++ toolchain."
    } finally {
        if ($staging -and (Test-Path -LiteralPath $staging)) {
            Remove-Item -LiteralPath $staging -Force -ErrorAction SilentlyContinue
        }
        if (Test-Path -LiteralPath $tempDir) {
            Remove-Item -LiteralPath $tempDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

Install-Cmint
