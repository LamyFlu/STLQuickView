param(
    [string]$WixPath,
    # Raise the version in VERSION before building, e.g. -Bump Patch turns 1.1.0 into 1.1.1.
    [ValidateSet('Major', 'Minor', 'Patch')][string]$Bump
)

$ErrorActionPreference = 'Stop'
if (-not $WixPath) {
    $localWix = Join-Path $PSScriptRoot '..\build-tools\wix\wix.exe'
    $WixPath = if (Test-Path -LiteralPath $localWix) { $localWix } else { (Get-Command wix).Source }
}
$WixPath = (Get-Item -LiteralPath $WixPath).FullName

$versionFile = Join-Path $PSScriptRoot 'VERSION'
$version = (Get-Content -LiteralPath $versionFile -TotalCount 1).Trim()
if ($Bump -and $version -match '-') { throw "-Bump works on plain versions; edit VERSION by hand ('$version')." }
if ($Bump) {
    if ($version -notmatch '^\d+\.\d+\.\d+$') { throw "VERSION must look like 1.2.3 (found '$version')." }
    [int[]]$v = $version.Split('.')
    switch ($Bump) {
        'Major' { $v = @(($v[0] + 1), 0, 0) }
        'Minor' { $v = @($v[0], ($v[1] + 1), 0) }
        'Patch' { $v = @($v[0], $v[1], ($v[2] + 1)) }
    }
    $version = $v -join '.'
    Set-Content -LiteralPath $versionFile -Value $version -Encoding ascii
    Write-Host "VERSION -> $version"
}

# The MSI version is the numbers only (2.0.0-beta installs as 2.0.0 and is shown as "2.0.0 Beta").
if ($version -notmatch '^(\d+\.\d+\.\d+)(?:-([0-9A-Za-z]+))?$') { throw "VERSION must look like 1.2.3 or 1.2.3-beta (found '$version')." }
$msiVersion = $Matches[1]
$label = $msiVersion
if ($Matches[2]) { $label += ' ' + $Matches[2].Substring(0, 1).ToUpperInvariant() + $Matches[2].Substring(1) }

# Windows Installer automation (late-bound COM).
function Invoke-Com($object, [string]$name, [object[]]$arguments = @(), [string]$kind = 'InvokeMethod') {
    $object.GetType().InvokeMember($name, [Reflection.BindingFlags]$kind, $null, $object, $arguments)
}

# The English MSI is the base. Traditional Chinese is embedded as a transform ("zhTW"). The setup's
# first page asks for the language; choosing Chinese starts msiexec again with TRANSFORMS=:zhTW
# (installer\actions.cpp, RelaunchInChinese).
$base = @{ Culture = 'en-US'; Language = 1033; SummaryCodepage = 1252 }
$transforms = @(@{ Culture = 'zh-TW'; Language = 1028; SummaryCodepage = 950; Storage = 'zhTW' })

& (Join-Path $PSScriptRoot 'build.ps1') -Installer
Push-Location $PSScriptRoot
try {
    $productCode = '{' + [guid]::NewGuid().ToString().ToUpperInvariant() + '}'
    $msi = "dist\StlQuickView-$version-win-x64.msi"
    foreach ($language in @($base) + $transforms) {
        $out = if ($language -eq $base) { $msi } else { "build\wix\StlQuickView-$($language.Culture).msi" }
        $wixArgs = @(
            'build', '-arch', 'x64', '-ext', 'WixToolset.UI.wixext', '-culture', $language.Culture,
            '-loc', "installer\$($language.Culture).wxl", '-pdbtype', 'none',
            '-intermediatefolder', "build\wix\$($language.Culture)",
            '-d', "Version=$msiVersion", '-d', "VersionLabel=$label", '-d', "Language=$($language.Language)", '-d', "SummaryCodepage=$($language.SummaryCodepage)",
            '-d', "ProductCode=$productCode",
            '-out', $out, 'installer\Package.wxs'
        )
        & $WixPath @wixArgs
        if ($LASTEXITCODE -ne 0) { throw "MSI build failed for $($language.Culture) ($LASTEXITCODE)." }
    }

    $installer = New-Object -ComObject WindowsInstaller.Installer
    # The English setup closes quietly after starting the Chinese one: no "setup was interrupted" page.
    foreach ($language in @($base) + $transforms) {
        $out = if ($language -eq $base) { $msi } else { "build\wix\StlQuickView-$($language.Culture).msi" }
        $database = Invoke-Com $installer 'OpenDatabase' @((Resolve-Path $out).Path, 1)
        $view = Invoke-Com $database 'OpenView' @("UPDATE ``InstallUISequence`` SET ``Condition`` = 'NOT QV_RELAUNCHED' WHERE ``Action`` = 'UserExit'")
        Invoke-Com $view 'Execute' | Out-Null
        Invoke-Com $view 'Close' | Out-Null
        Invoke-Com $database 'Commit' | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($view) | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($database) | Out-Null
    }

    $languages = @($base.Language)
    foreach ($language in $transforms) {
        $mst = [string](Join-Path $PSScriptRoot "build\wix\$($language.Culture).mst")
        Remove-Item -LiteralPath $mst -ErrorAction SilentlyContinue
        $reference = Invoke-Com $installer 'OpenDatabase' @((Resolve-Path $msi).Path, 0)
        $localized = Invoke-Com $installer 'OpenDatabase' @((Resolve-Path "build\wix\StlQuickView-$($language.Culture).msi").Path, 0)
        Invoke-Com $localized 'GenerateTransform' @($reference, $mst) | Out-Null
        Invoke-Com $localized 'CreateTransformSummaryInfo' @($reference, $mst, 0, 0) | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($localized) | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($reference) | Out-Null

        $database = Invoke-Com $installer 'OpenDatabase' @((Resolve-Path $msi).Path, 1)
        $view = Invoke-Com $database 'OpenView' @('SELECT `Name`, `Data` FROM `_Storages`')
        $record = Invoke-Com $installer 'CreateRecord' @(2)
        Invoke-Com $record 'StringData' @(1, $language.Storage) 'SetProperty' | Out-Null
        Invoke-Com $record 'SetStream' @(2, $mst) | Out-Null
        Invoke-Com $view 'Modify' @(3, $record) | Out-Null   # msiViewModifyAssign
        Invoke-Com $view 'Close' | Out-Null
        Invoke-Com $database 'Commit' | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($view) | Out-Null
        [Runtime.InteropServices.Marshal]::ReleaseComObject($database) | Out-Null
    }
    # Only English in the summary's Template: Windows applies no language transform by itself.
    $database = Invoke-Com $installer 'OpenDatabase' @((Resolve-Path $msi).Path, 1)
    $summary = Invoke-Com $database 'SummaryInformation' @(1) 'GetProperty'
    Invoke-Com $summary 'Property' @(7, "x64;$($languages -join ',')") 'SetProperty' | Out-Null
    Invoke-Com $summary 'Persist' | Out-Null
    Invoke-Com $database 'Commit' | Out-Null
    [Runtime.InteropServices.Marshal]::ReleaseComObject($summary) | Out-Null
    [Runtime.InteropServices.Marshal]::ReleaseComObject($database) | Out-Null
    [Runtime.InteropServices.Marshal]::ReleaseComObject($installer) | Out-Null

    $zip = "dist\StlQuickView-$version-win-x64.zip"
    $portableFiles = @(
        'dist\StlQuickView.exe', 'dist\StlQuickViewShell.dll', 'dist\Setup.ps1', 'dist\README.md',
        'LICENSE', 'THIRD_PARTY_NOTICES.md'
    )
    Compress-Archive -Force -DestinationPath $zip -LiteralPath $portableFiles
} finally {
    Pop-Location
}
Write-Host "Built dist\StlQuickView-$version-win-x64.msi (English, Traditional Chinese) and .zip"
