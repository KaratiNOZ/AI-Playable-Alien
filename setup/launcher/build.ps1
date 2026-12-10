param(
  [Parameter(Mandatory = $true)][string]$Output,
  [Parameter(Mandatory = $true)][string]$Intermediate
)
$ErrorActionPreference = 'Stop'
$framework = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319'
$wpf = Join-Path $framework 'WPF'
$null = New-Item -ItemType Directory -Path $Intermediate, (Split-Path -Parent $Output) -Force
$resources = Join-Path $Intermediate 'AlienModSetup.g.resources'
$writer = [Resources.ResourceWriter]::new($resources)
try {
  foreach ($name in 'launcher.ico', 'Unbounded-Medium.ttf', 'Unbounded-SemiBold.ttf',
    'InterTight-Regular.ttf', 'InterTight-Medium.ttf', 'InterTight-SemiBold.ttf') {
    $stream = [IO.File]::OpenRead((Join-Path $PSScriptRoot "assets\$name"))
    $writer.AddResource("assets/$($name.ToLowerInvariant())", $stream, $true)
  }
} finally {
  $writer.Dispose()
}
$layout = Join-Path $PSScriptRoot 'Launcher.xaml'
$strings = Join-Path (Split-Path -Parent $PSScriptRoot) 'strings.h'
$uiStrings = Join-Path $PSScriptRoot 'ui.tsv'
$manifest = Join-Path $PSScriptRoot 'launcher.manifest'
$license = Join-Path $PSScriptRoot 'assets\OFL.txt'
$headingLicense = Join-Path $PSScriptRoot 'assets\Unbounded-OFL.txt'
$bodyLicense = Join-Path $PSScriptRoot 'assets\InterTight-OFL.txt'
$icon = Join-Path $PSScriptRoot 'assets\launcher.ico'
$versionHeader = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'version.h'
$packageVersion = [regex]::Match((Get-Content -Raw -LiteralPath $versionHeader), '(?m)^#define\s+ALIENMOD_VERSION_STR\s+"([0-9.]+(?:-beta)?)"')
if (!$packageVersion.Success) { throw 'ALIENMOD_VERSION_STR is missing from version.h' }
$versionSource = Join-Path $Intermediate 'LauncherVersion.cs'
Set-Content -LiteralPath $versionSource -Encoding UTF8 -Value ('[assembly: System.Reflection.AssemblyInformationalVersion("' + $packageVersion.Groups[1].Value + '")]')
$arguments = @(
  '/nologo', '/target:winexe', '/optimize+', '/codepage:65001', "/out:$Output",
  "/win32manifest:$manifest", "/win32icon:$icon", "/resource:$resources,AlienModSetup.g.resources",
  "/resource:$layout,Launcher.xaml", "/resource:$strings,strings.h", "/resource:$uiStrings,ui.tsv", "/resource:$license,Barlow-OFL.txt",
  "/resource:$headingLicense,Unbounded-OFL.txt", "/resource:$bodyLicense,InterTight-OFL.txt",
  "/reference:$wpf\PresentationCore.dll", "/reference:$wpf\PresentationFramework.dll",
  "/reference:$wpf\WindowsBase.dll", "/reference:$framework\System.Xaml.dll", '/reference:System.Windows.Forms.dll',
  '/reference:System.Runtime.Serialization.dll', '/reference:System.IO.Compression.dll', '/reference:System.IO.Compression.FileSystem.dll',
  (Join-Path $PSScriptRoot 'Launcher.cs'), (Join-Path $PSScriptRoot 'PosterTypography.cs'),
  (Join-Path $PSScriptRoot 'Updater.cs'), $versionSource
)
& "$framework\csc.exe" @arguments
exit $LASTEXITCODE
