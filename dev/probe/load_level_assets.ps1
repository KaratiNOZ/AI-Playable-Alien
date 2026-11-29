# Read-only asset inspection through the user's installed OpenCAGE library.
param([string]$Level = 'DLC\SALVAGEMODE1')
$ErrorActionPreference = 'Stop'
$global:ocDir = 'C:\Program Files (x86)\Steam\steamapps\common\OpenCAGE'
# CathodeLib dependencies (System.Numerics.Vectors etc.) live next to it, not in the GAC.
# Cache by simple name: a version mismatch must not re-enter the resolver (stack overflow).
$global:ocCache = @{}
# Pure mscorlib calls only: cmdlets/New-Object inside the handler can load assemblies
# and re-enter the resolver until the stack overflows.
$resolve = [ResolveEventHandler]{
    param($sender, $e)
    $simple = $e.Name.Split(',')[0]
    if ($global:ocCache.ContainsKey($simple)) { return $global:ocCache[$simple] }
    $path = [IO.Path]::Combine($global:ocDir, $simple + '.dll')
    if ([IO.File]::Exists($path)) {
        $global:ocCache[$simple] = $null  # sentinel: Load must not re-enter the resolver
        $asm = [Reflection.Assembly]::Load([IO.File]::ReadAllBytes($path))
        $global:ocCache[$simple] = $asm
        return $asm
    }
    return $null
}
[AppDomain]::CurrentDomain.add_AssemblyResolve($resolve)
$cathode = [Reflection.Assembly]::Load([IO.File]::ReadAllBytes("$global:ocDir\CathodeLib.dll"))
$assetRoot = 'C:\Program Files (x86)\Steam\steamapps\common\Alien Isolation\DATA\ENV\PRODUCTION\' + $Level + '\WORLD\'
function New-CathodeAsset($Name, $Arguments) {
    [Activator]::CreateInstance($cathode.GetType('CATHODE.' + $Name), [object[]]$Arguments)
}
# Commands' parser requires non-null supporting containers, even for inspection.
$animationStrings = New-CathodeAsset AnimationStrings @("$PSScriptRoot\..\..\build-ghidra\ANIM_STRING_DB.BIN")
$environmentAnimations = New-CathodeAsset EnvironmentAnimations @(($assetRoot + 'ENVIRONMENT_ANIMATION.DAT'), $animationStrings)
$physicsAsset = New-CathodeAsset HavokPackfile @($assetRoot + 'PHYSICS.HKX')
$collisionAsset = New-CathodeAsset CollisionMaps @(($assetRoot + 'COLLISION.MAP'), $null, $null, $physicsAsset)
$renderableAsset = New-CathodeAsset RenderableElements @(($assetRoot + 'REDS.BIN'), $null, $null)
$commandsAsset = New-CathodeAsset Commands @(($assetRoot + 'COMMANDS.PAK'), $environmentAnimations,
    $collisionAsset, $renderableAsset, $physicsAsset, $null, $null)
if (!$commandsAsset.Loaded) { throw "Could not read level commands: $Level" }
