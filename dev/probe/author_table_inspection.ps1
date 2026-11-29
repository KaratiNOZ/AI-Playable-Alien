# Build a test COMMANDS.PAK in the workspace. Never writes into the game.
[CmdletBinding()]
param(
    [string]$OutputDirectory = "$PSScriptRoot\..\..\build-ghidra\table-inspection",
    [string]$SourcePackage,
    [string]$Level = 'SCI_HospitalLower'
)

. "$PSScriptRoot\load_level_assets.ps1" -Level $Level
$output = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName
$package = Join-Path $output 'COMMANDS.PAK'
$installed = Join-Path $assetRoot 'COMMANDS.PAK'
$source = if ($SourcePackage) { (Get-Item -LiteralPath $SourcePackage).FullName } else { $installed }
if ($package -eq $source -or $package -eq $installed) { throw 'Use a staging directory outside the game.' }

function Read-Commands([string]$Path) {
    $result = New-CathodeAsset Commands @($Path, $environmentAnimations, $collisionAsset,
        $renderableAsset, $physicsAsset, $null, $null)
    if (!$result.Loaded) { throw "Unable to read $Path" }
    $result
}

function ShortId([string]$Hex) {
    [CATHODE.Scripting.ShortGuid]::new([Convert]::ToUInt32($Hex, 16))
}

$lowName = 'Archetypes\Jobs\SearchFlareHidingSpotLow'
$deskName = 'Archetypes\Jobs\SearchFlareHidingSpotDesk'
$clip = 'job_flare_hiding_spot_desk_001'
$deskId = ShortId '923CDA13'
if ($source -ne $installed) { $commandsAsset = Read-Commands $source }
$root = $commandsAsset.EntryPoints[0]
if ($commandsAsset.GetComposite($deskName) -or $commandsAsset.GetComposite($deskId)) {
    throw 'The furniture job already exists. Start from an original package.'
}

# The approach side is chosen per object. Boxes, shelves and furniture backed
# against a wall do not automatically become inspection points.
$curated = if ($Level -eq 'SCI_HospitalLower') { @(
    @{ Id='C62C03BE'; Kind='kDeskInspection'; Object='Lab_Table'
       Path=@('20F63625','9C8B878A','3A6010D2'); X=31.34353; Z=-38.29965; Dx=1.25; Dz=0 },
    @{ Id='C62C03BF'; Kind='kBedInspection'; Object='Bed_02'
       Path=@('20F63625','9C8B878A','C46D15C5','53BB97AF'); X=20.07046; Z=-30.6301; Dx=.21; Dz=-1.46 }
) }
$ci = [Globalization.CultureInfo]::InvariantCulture
$points = [Collections.Generic.List[object]]::new()
$mapped = @{}
foreach ($p in $curated) {
    $p.PointId = ShortId $p.Id
    if ($root.GetEntityByID($p.PointId)) { throw "The point ID already exists: $($p.Id)" }
    $ids = [CATHODE.Scripting.ShortGuid[]]@($p.Path | ForEach-Object { ShortId $_ })
    $parent = $root
    foreach ($id in $ids) {
        $entity = $parent.GetEntityByID($id)
        if (!$entity) { throw "Missing furniture path for $($p.Object)" }
        $parent = $commandsAsset.GetComposite($entity.function)
    }
    $path = [CATHODE.Scripting.EntityPath]::new($ids)
    $objectPos = $commandsAsset.Utils.CalculateInstancedPosition($path).Item1
    if (!$parent.name.EndsWith('\' + $p.Object, [StringComparison]::OrdinalIgnoreCase) -or
        [Math]::Abs($objectPos.X - $p.X) -gt .01 -or [Math]::Abs($objectPos.Z - $p.Z) -gt .01) {
        throw "Furniture has moved or changed: $($p.Object)"
    }
    $p.Position = [System.Numerics.Vector3]::new(($objectPos.X + $p.Dx), $objectPos.Y, ($objectPos.Z + $p.Dz))
    $p.Yaw = [single]([Math]::Atan2(-$p.Dx, -$p.Dz) * 180 / [Math]::PI)
    $mapped[$p.Path -join '/'] = $true
    $points.Add($p)
}

$composites = @{}
foreach ($name in $commandsAsset.GetCompositeNames()) {
    $composite = $commandsAsset.GetComposite($name)
    $composites[$composite.shortGUID.AsUInt32] = $composite
}
$beds = '^AYZ\\_PROPS_\\STATIC\\SCIENCE\\(BED(_0[2-5])?|MORGUE_GURNEY(_LOW)?|OPERATINGTABLE|MORGUE_OPERATINGTABLE)$'
$desks = '^AYZ\\(SCIENCE\\FEATURE_SML\\DESK\\LAB_TABLE(_SMALL)?|HABITATION\\FEATURE_SML\\(SET_B\\TABLE_ROUND|TABLE_(LONG|MED|RND))|_PROPS_\\STATIC\\HABITATION\\(TABLESQR(_02)?|TABLE_REC|TABLE_TORRENS|TABLERND)|_PROPS_\\STATIC\\SCIENCE\\TABLE_(DESK_SIZE|WAITINGROOM))$'
$seen = @{}
function Walk-Furniture($Comp, $Ids, $Ancestors) {
    if ($Ids.Count -gt 26 -or $Ancestors -contains $Comp.shortGUID.AsUInt32) { return }
    $anc = @($Ancestors) + @($Comp.shortGUID.AsUInt32)
    foreach ($entity in $Comp.functions_dictionary.Values) {
        $sub = $composites[$entity.function.AsUInt32]
        if (!$sub) { continue }
        $childIds = @($Ids) + @($entity.shortGUID)
        $bed = $sub.name -match $beds
        if ($bed -or $sub.name -match $desks) {
            $key = ($childIds | ForEach-Object { $_.AsUInt32.ToString('X8') }) -join '/'
            if ($mapped.ContainsKey($key)) { continue }
            $path = [CATHODE.Scripting.EntityPath]::new([CATHODE.Scripting.ShortGuid[]]$childIds)
            $frame = $commandsAsset.Utils.CalculateInstancedPosition($path)
            $center = $frame.Item1
            $location = '{0},{1},{2}' -f [Math]::Round($center.X, 1), [Math]::Round($center.Y, 1), [Math]::Round($center.Z, 1)
            if ($seen.ContainsKey($location)) { continue }
            $seen[$location] = $true
            $group = [CATHODE.Scripting.ShortGuidUtils]::Generate("UnderFurniture $Level $key", $false).AsUInt32
            # Beds/gurneys are accessed along their long sides. Tables use
            # the two sides corresponding to the Lab_Table orientation.
            $axis = if ($bed) { [System.Numerics.Vector3]::UnitX } else { [System.Numerics.Vector3]::UnitZ }
            $dir = [System.Numerics.Vector3]::Transform($axis, $frame.Item2)
            $length = [Math]::Sqrt($dir.X * $dir.X + $dir.Z * $dir.Z)
            if ($length -lt .85) { continue }
            $distance = if ($bed) { 1.45 } else { 1.30 }
            $kind = if ($bed) { 'kBedInspection' } else { 'kDeskInspection' }
            foreach ($side in -1, 1) {
                $dx = $dir.X / $length * $side * $distance
                $dz = $dir.Z / $length * $side * $distance
                $pos = [System.Numerics.Vector3]::new(($center.X + $dx), $center.Y, ($center.Z + $dz))
                $pointId = [CATHODE.Scripting.ShortGuidUtils]::Generate("UnderFurniture $Level $key $side", $false)
                if ($root.GetEntityByID($pointId)) { throw "Furniture point ID collides: $key" }
                $points.Add(@{Id=$pointId.AsUInt32.ToString('X8'); PointId=$pointId; Kind=$kind; Object=$sub.name
                    Center=$center; Group=$group; Position=$pos; Yaw=[single]([Math]::Atan2(-$dx, -$dz)*180/[Math]::PI)})
            }
            continue
        }
        Walk-Furniture $sub $childIds $anc
    }
}
Walk-Furniture $root @() @()
if (!$points.Count) { Write-Output "No supported furniture in $Level"; return }

$frames = @(foreach ($p in $points) {
    @{ Id=$p.Id; X=$p.Position.X; Y=$p.Position.Y; Z=$p.Position.Z; Yaw=$p.Yaw }
})
$framePath = Join-Path $output 'furniture_frames.json'
ConvertTo-Json -InputObject $frames | Set-Content $framePath -Encoding Ascii
$nameHash = [CATHODE.Scripting.ShortGuidUtils]::Generate($deskName.ToUpperInvariant(), $false).AsUInt32.ToString('X8')
$clipHash = [CATHODE.Scripting.ShortGuidUtils]::Generate($clip, $false).AsUInt32.ToString('X8')
rtk proxy python "$PSScriptRoot\append_table_job.py" $source $package --points $framePath --name-hash $nameHash --clip-hash $clipHash
if ($LASTEXITCODE -ne 0) { throw 'Unable to append the staged job.' }

$loaded = Read-Commands $package
$loadedDesk = $loaded.GetComposite($deskId)
$loadedRoot = $loaded.EntryPoints[0]
$animation = $loadedDesk.GetEntityByID((ShortId '893C7675'))
$job = $loadedDesk.GetEntityByID((ShortId '073733A4'))
if ($animation.GetParameter('Animation').content.value -ne $clip -or
    $loaded.GetComposite($job.function).name -ne 'Archetypes\Jobs\Base\BaseSearchFlareJob' -or
    $loaded.GetComposite($lowName).GetEntityByID($animation.shortGUID).GetParameter('Animation').content.value -ne 'job_flare_hiding_spot_low_001') {
    throw 'The staged desk or original locker job did not survive reload.'
}
function FloatLiteral([single]$value) {
    $s = $value.ToString('R', $ci)
    if ($s -notmatch '[.eE]') { $s += '.0' }
    $s + 'f'
}
$rows = foreach ($p in $points) {
    $point = $loadedRoot.GetEntityByID($p.PointId)
    $rotation = $point.GetParameter('position').content.rotation
    $animationPath = [CATHODE.Scripting.EntityPath]::new([CATHODE.Scripting.ShortGuid[]]@($p.PointId, $animation.shortGUID))
    $jobPath = [CATHODE.Scripting.EntityPath]::new([CATHODE.Scripting.ShortGuid[]]@($p.PointId, $job.shortGUID))
    $loadedPosition = $loaded.Utils.CalculateInstancedPosition($animationPath).Item1
    if ($point.function.AsUInt32 -ne $deskId.AsUInt32 -or
        [System.Numerics.Vector3]::Distance($loadedPosition, $p.Position) -gt .001 -or
        [Math]::Abs($rotation.Y - $p.Yaw) -gt .001) {
        throw "Staged approach mismatch: $($p.Object)"
    }
    $xyz = ($loadedPosition.X, $loadedPosition.Y, $loadedPosition.Z | ForEach-Object { FloatLiteral $_ }) -join ','
    $extra = if ($p.ContainsKey('Center')) {
        $center = ($p.Center.X, $p.Center.Y, $p.Center.Z | ForEach-Object { FloatLiteral $_ }) -join ','
        ',{{{0}}},0x{1:X8}u' -f $center, $p.Group
    } else { '' }
    '  {{"{6}",0x{0:X8}u,0x{1:X8}u,0x{2:X8}u,{{{3}}},{4},0x{5:X8}u{7}}},' -f
        $p.PointId.AsUInt32, $animation.shortGUID.AsUInt32, $animationPath.GenerateCompositeInstanceID($true).AsUInt32,
        $xyz, $p.Kind, $jobPath.GenerateCompositeInstanceID($false).AsUInt32, $Level.Replace('\','\\'), $extra
}
$rows | Set-Content (Join-Path $output 'table_inspection_points.inc') -Encoding Ascii
Write-Output "$Level - $($rows.Count) furniture approach points"
