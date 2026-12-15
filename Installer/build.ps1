# Builds the UAC2-Win7 installer from a clean checkout, the same way every time:
#   1. downloads libwdi 1.5.1 (checked against its SHA-256), unpacks it and applies
#      libwdi\libwdi-1.5.1.patch;
#   2. lays out the libusbK 3.0.7 driver files from DriverPackages for libwdi to embed;
#   3. builds libwdi, uac2bind, uaclib, the ASIO driver (32- and 64-bit) and the tools;
#   4. compiles uac2win7.iss with Inno Setup 6 into Installer\Output.
#
# Needs Visual Studio 2022 (C++ with the v143 toolset and a Windows 10/11 SDK), Git,
# Inno Setup 6 (ISCC.exe) and the ASIO SDK in "ASIO SDK". Run from any folder:
#   powershell -ExecutionPolicy Bypass -File Installer\build.ps1 [-Version 0.3.0]
#
# Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see LICENSE-bsd.txt.

param(
	[string]$Version = '0.3.0',
	[string]$Iscc = ''
)

$ErrorActionPreference = 'Stop'
$installer = $PSScriptRoot
$root = Split-Path $installer -Parent
$build = Join-Path $installer 'build'

$libwdiVersion = '1.5.1'
$libwdiUrl = "https://codeload.github.com/pbatard/libwdi/zip/refs/tags/v$libwdiVersion"
$libwdiSha256 = '746547AAF927CAE44C75512D763941805928427F4BA4DF3DBB40C3F7F561821E'
# The files the patch changes, as LF text: the archive has some of them with CRLF.
$patchedFiles = 'msvc/config.h', 'libwdi/embedder_files.h', 'libwdi/.msvc/libwdi_static.vcxproj',
	'libwdi/.msvc/libwdi_dll.vcxproj'

function Step($text) { Write-Host "== $text" -ForegroundColor Cyan }

function Find-MSBuild {
	$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
	if (Test-Path $vswhere) {
		$path = & $vswhere -latest -version '[17.0,18.0)' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
		if ($path) { return $path }
	}
	throw 'MSBuild from Visual Studio 2022 not found'
}

function Find-Iscc {
	if ($Iscc) { return $Iscc }
	foreach ($dir in "$env:LOCALAPPDATA\Programs\Inno Setup 6", "${env:ProgramFiles(x86)}\Inno Setup 6", "$env:ProgramFiles\Inno Setup 6") {
		$path = Join-Path $dir 'ISCC.exe'
		if (Test-Path $path) { return $path }
	}
	throw 'Inno Setup 6 (ISCC.exe) not found; pass -Iscc'
}

function Invoke-MSBuild([string]$project, [string]$platform, [string[]]$extra = @()) {
	Write-Host "   $([IO.Path]::GetFileName($project)) $platform $extra"
	& $script:msbuild $project -nologo -v:m -p:Configuration=Release "-p:Platform=$platform" @extra
	if ($LASTEXITCODE) { throw "building $project ($platform) failed" }
}

$msbuild = Find-MSBuild
$isccPath = Find-Iscc
if (-not (Test-Path (Join-Path $root 'ASIO SDK\common\asio.h'))) {
	throw 'the ASIO SDK is missing: unpack ASIO SDK 2.3 into "ASIO SDK" (see README.md)'
}
New-Item -ItemType Directory -Force $build | Out-Null

Step "libwdi $libwdiVersion"
$zip = Join-Path $build "libwdi-$libwdiVersion.zip"
if (-not (Test-Path $zip)) {
	[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
	Invoke-WebRequest -UseBasicParsing -Uri $libwdiUrl -OutFile $zip
}
$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash
if ($hash -ne $libwdiSha256) {
	throw "$zip has SHA-256 $hash, expected ${libwdiSha256}: delete it to download it again"
}
$libwdi = Join-Path $build "libwdi-$libwdiVersion"
if (Test-Path $libwdi) { Remove-Item -Recurse -Force $libwdi }
Expand-Archive -Path $zip -DestinationPath $build
foreach ($f in $patchedFiles) {
	$p = Join-Path $libwdi $f
	$bytes = [IO.File]::ReadAllBytes($p)
	$text = [Text.Encoding]::UTF8.GetString($bytes)   # keeps a BOM as U+FEFF, written back as is
	[IO.File]::WriteAllBytes($p, [Text.Encoding]::UTF8.GetBytes($text.Replace("`r`n", "`n")))
}
# Run from the top of the repository: git apply skips paths outside the current folder.
# --directory puts the patch's paths under the unpacked tree, which Git ignores.
Push-Location $root
try {
	& git -c core.autocrlf=false apply --whitespace=nowarn "--directory=Installer/build/libwdi-$libwdiVersion" `
		(Join-Path $installer "libwdi\libwdi-$libwdiVersion.patch")
	if ($LASTEXITCODE) { throw 'applying the libwdi patch failed' }
} finally { Pop-Location }

Step 'libusbK 3.0.7 driver files for libwdi'
$libusbK = Join-Path $build 'libusbK-3.0.7'
if (Test-Path $libusbK) { Remove-Item -Recurse -Force $libusbK }
$packages = Join-Path $root 'DriverPackages'
$layout = @{
	'sys\x86\libusbK.sys' = 'x86\libusbK.sys'
	'sys\x86\WdfCoInstaller01009.dll' = 'x86\WdfCoInstaller01009.dll'
	'sys\amd64\libusbK.sys' = 'amd64\libusbK.sys'
	'sys\amd64\WdfCoInstaller01009.dll' = 'amd64\WdfCoInstaller01009.dll'
	'dll\x86\libusbK.dll' = 'x86\libusbK_x86.dll'
	'dll\x86\libusb0.dll' = 'x86\libusb0_x86.dll'
	'dll\amd64\libusbK.dll' = 'amd64\libusbK.dll'
	'dll\amd64\libusb0.dll' = 'amd64\libusb0.dll'
}
foreach ($to in $layout.Keys) {
	$dest = Join-Path $libusbK $to
	New-Item -ItemType Directory -Force (Split-Path $dest -Parent) | Out-Null
	Copy-Item (Join-Path $packages $layout[$to]) $dest
}

Step 'building'
# The solution target builds the embedder, both helper installers and the static library.
Invoke-MSBuild (Join-Path $libwdi 'libwdi.sln') 'Win32' @('-t:examples\wdi-simple')
Invoke-MSBuild (Join-Path $root 'uac2bind\uac2bind.vcxproj') 'Win32'
$oldToolset = @('-p:PlatformToolset=v143', '-p:WindowsTargetPlatformVersion=10.0')
foreach ($platform in 'Win32', 'x64') {
	Invoke-MSBuild (Join-Path $root 'uaclib\uaclib.vcxproj') $platform $oldToolset
	Invoke-MSBuild (Join-Path $root 'Driver\asiouac2.vcxproj') $platform $oldToolset
}
Invoke-MSBuild (Join-Path $root 'uac2probe\uac2probe.vcxproj') 'Win32'
Invoke-MSBuild (Join-Path $root 'uac2play\uac2play.vcxproj') 'Win32'

Step 'installer'
& $isccPath /Q "/DAppVersion=$Version" (Join-Path $installer 'uac2win7.iss')
if ($LASTEXITCODE) { throw 'Inno Setup failed' }
Get-ChildItem (Join-Path $installer 'Output') -Filter "UAC2-Win7-$Version-setup.exe" | ForEach-Object {
	"{0}  {1:N0} bytes  SHA-256 {2}" -f $_.FullName, $_.Length, (Get-FileHash -Algorithm SHA256 $_.FullName).Hash
}
