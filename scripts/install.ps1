$ErrorActionPreference = 'Stop'

function Install-Cmint {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

    $repo = if ($env:CMINT_REPO) { $env:CMINT_REPO } else { 'jacshuo/cmint' }
    $installDir = if ($env:CMINT_INSTALL_DIR) { $env:CMINT_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA 'cmint\bin' }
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
        $release = Invoke-RestMethod -Uri "https://api.github.com/repos/$repo/releases/latest" -Headers @{ 'User-Agent' = 'cmint-installer' }
        if (-not $release -or -not $release.tag_name) {
            throw "Could not resolve latest release from https://api.github.com/repos/$repo/releases/latest"
        }
        $resolvedVersion = ([string]$release.tag_name).TrimStart('v')
    }

    $tag = "v$resolvedVersion"
    $archive = "cmint-$resolvedVersion-$platform.zip"
    $baseUrl = "https://github.com/$repo/releases/download/$tag"

    $tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("cmint-install-" + [System.Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $tempDir -Force | Out-Null
    $staging = $null

    try {
        $archivePath = Join-Path $tempDir $archive
        $sumsPath = Join-Path $tempDir 'SHA256SUMS.txt'

        Write-Host "Downloading cmint $tag ($platform)..."
        Invoke-WebRequest -Uri "$baseUrl/$archive" -OutFile $archivePath -UseBasicParsing
        Invoke-WebRequest -Uri "$baseUrl/SHA256SUMS.txt" -OutFile $sumsPath -UseBasicParsing

        $expected = $null
        foreach ($line in (Get-Content -LiteralPath $sumsPath)) {
            if ($line -match '^([0-9a-fA-F]{64})\s+(.+)$' -and $Matches[2].Trim() -eq $archive) {
                $expected = $Matches[1].ToLower()
                break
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

        New-Item -ItemType Directory -Path $installDir -Force | Out-Null
        $binaryDest = Join-Path $installDir 'cmint.exe'

        # Clean up any leftover backups from a previous self-upgrade.
        Get-ChildItem -LiteralPath $installDir -Filter 'cmint.exe.old*' -File -ErrorAction SilentlyContinue |
            Remove-Item -Force -ErrorAction SilentlyContinue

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

        $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
        $entries = @()
        if ($userPath) {
            $entries = @($userPath.Split(';') | Where-Object { $_ -ne '' })
        }
        if ($entries -notcontains $installDir) {
            $newUserPath = (($entries + $installDir) -join ';')
            [Environment]::SetEnvironmentVariable('Path', $newUserPath, 'User')
            Write-Host "Added $installDir to your user PATH."
        }
        $currentEntries = if ($env:Path) { @($env:Path.Split(';')) } else { @() }
        if ($currentEntries -notcontains $installDir) {
            $env:Path = if ($env:Path) { "$installDir;$env:Path" } else { $installDir }
        }

        $installedVersion = & $binaryDest --version
        Write-Host "Installed $installedVersion to $binaryDest"
        Write-Host "Run 'cmint doctor' to inspect your local C++ toolchain."
    } finally {
        if ($staging -and (Test-Path -LiteralPath $staging)) {
            Remove-Item -LiteralPath $staging -Force -ErrorAction SilentlyContinue
        }
        Remove-Item -LiteralPath $tempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Install-Cmint
