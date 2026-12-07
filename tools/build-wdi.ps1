# SPDX-License-Identifier: ISC
[CmdletBinding()]
param(
    [string]$KitRoot = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$KitVersion = '10.0.28000.0',
    [string]$CertificateThumbprint
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$kit = (Resolve-Path -LiteralPath $KitRoot).Path
$out = Join-Path $root 'build\wdi'
$include = Join-Path $kit "Include\$KitVersion"
$lib = Join-Path $kit "Lib\$KitVersion\km\x64"
$findVS = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $findVS -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Install the Visual Studio Desktop development with C++ workload.' }
$msvc = (Get-Content "$vs\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt" -Raw).Trim()
$vc = "$vs\VC\Tools\MSVC\$msvc"
$bin = "$vc\bin\Hostx64\x64"

function Invoke-Tool([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$exe failed with exit code $LASTEXITCODE" }
}

$fw = Join-Path $root 'packaging\firmware'
$sha = [Security.Cryptography.SHA256]::Create()
try {
    foreach ($line in Get-Content "$fw\SHA256SUMS") {
        $digest, $name = $line -split '\s+', 2
        $actual = $sha.ComputeHash([IO.File]::ReadAllBytes((Join-Path $fw $name)))
        if ([BitConverter]::ToString($actual).Replace('-','') -ne $digest) { throw "SHA-256 mismatch for $name" }
    }
} finally { $sha.Dispose() }
New-Item -ItemType Directory -Force $out | Out-Null
$argsCL = @('/nologo','/c','/kernel','/GS','/guard:cf','/W3','/WX','/O2','/Zi','/Zp8',
    '/D_AMD64_', '/DAMD64','/DNDIS_MINIPORT_DRIVER','/DNDIS650_MINIPORT=1','/DNDIS_WDM=1',
    '/D_WIN32_WINNT=0x0A00','/DNTDDI_VERSION=0x0A000008','/DBRCMF_WDI',
    "/I$include\km","/I$include\shared","/I$include\km\crt","/I$vc\include",
    "/Fd$out\compiler.pdb")
$sources = 'src\usb.c','src\wifi.c','wdi\scan.c','wdi\miniport.c','wdi\capabilities.c','wdi\control.c','wdi\station.c','wdi\frame.c','wdi\input.c','wdi\data.c','wdi\tlv-memory.cpp'
$objects = foreach ($source in $sources) {
    $obj = Join-Path $out (([IO.Path]::GetFileNameWithoutExtension($source)) + '.obj')
    Invoke-Tool "$bin\cl.exe" ($argsCL + "/Fo$obj" + (Join-Path $root $source)) | Out-Host
    $obj
}
Invoke-Tool "$bin\link.exe" (@('/nologo','/driver','/subsystem:native,10.00','/release','/debug:full',
    '/opt:ref','/opt:icf','/nodefaultlib','/integritycheck','/dynamicbase','/nxcompat','/guard:cf',
    '/entry:GsDriverEntry',"/out:$out\brcmfmacwdi.sys","/pdb:$out\brcmfmacwdi.pdb","/libpath:$lib") +
    $objects + @("$lib\wlan\1.0\TLVGeneratorParser.lib",'BufferOverflowFastFailK.lib','ndis.lib','ntoskrnl.lib','hal.lib','usbd.lib','wmilib.lib'))

Invoke-Tool "$kit\tools\$KitVersion\x64\infverif.exe" @('/w',"$root\wdi\brcmfmac.inf")
if (!$CertificateThumbprint) { return }
$cert = Get-Item -LiteralPath "Cert:\CurrentUser\My\$CertificateThumbprint"
if (!$cert.HasPrivateKey) { throw 'The signing certificate needs a private key.' }
# Use a fresh directory per build so failed signing never replaces a usable package.
$stage = Join-Path $out ('package-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $stage | Out-Null
Copy-Item "$out\brcmfmacwdi.sys","$root\wdi\brcmfmac.inf","$fw\brcmfmac43143.bin" -Destination $stage
$notices = foreach ($path in @("$root\LICENSE", "$fw\BCM43143-NOTICE.txt", "$fw\LICENCE.broadcom_bcm43xx")) {
    [IO.File]::ReadAllText($path) -replace '\r?\n', "`r`n"
}
[IO.File]::WriteAllText("$stage\LICENSES.txt", ($notices -join "`r`n"), [Text.Encoding]::UTF8)
$sign = "$kit\bin\$KitVersion\x64\signtool.exe"
$signArgs = @('sign','/fd','SHA256','/s','My','/sha1',$cert.Thumbprint)
Invoke-Tool $sign ($signArgs + "$stage\brcmfmacwdi.sys")
Invoke-Tool "$kit\bin\$KitVersion\x86\inf2cat.exe" @("/driver:$stage",'/os:10_VB_X64,10_CO_X64,10_NI_X64,10_GE_X64','/uselocaltime')
Invoke-Tool $sign ($signArgs + "$stage\brcmfmac.cat")
[IO.File]::WriteAllBytes("$stage\brcmfmac-test.cer", $cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert))
Copy-Item "$out\brcmfmacwdi.pdb" "$stage\..\$([IO.Path]::GetFileName($stage)).pdb"
Write-Output "Signed package: $stage"
