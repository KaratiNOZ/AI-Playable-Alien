# Export native suspicious-item / flare investigation animation commands (read-only).
# Finds CMD_PlayAnimation whose Animation matches suspicious_item_floor_*, suspicious_item_wall,
# job_flare_*, noisemaker* — the Alien's native item-inspection animations.
param([string]$Level = 'DLC\ChallengeMap16')
. "$PSScriptRoot\load_level_assets.ps1" -Level $Level
$script:rows = [Collections.Generic.List[object]]::new()
$pattern = 'suspicious_item|job_flare|noisemaker'
function Walk-Suspicious($Composite, $PathIds, $Ancestors) {
    if ($PathIds.Count -gt 26 -or $Ancestors -contains $Composite.shortGUID.AsUInt32) { return }
    foreach ($fn in $Composite.functions_dictionary.Values) {
        if ($fn.function.AsFunctionType.ToString() -ne 'CMD_PlayAnimation') { continue }
        $animParam = $fn.parameters | Where-Object { [CATHODE.Scripting.ShortGuidUtils]::FindString($_.name) -eq 'Animation' } | Select-Object -First 1
        if ($null -eq $animParam) { continue }
        $anim = [string]$animParam.content.value
        if ($anim -notmatch $pattern) { continue }
        $commandPath = [CATHODE.Scripting.EntityPath]::new([CATHODE.Scripting.ShortGuid[]](@($PathIds)+@($fn.shortGUID)))
        $instance = $commandPath.GenerateCompositeInstanceID($true)
        $markerLink = $fn.childLinks | Where-Object { [CATHODE.Scripting.ShortGuidUtils]::FindString($_.thisParamID) -eq 'Marker' } | Select-Object -First 1
        $pos = $null
        if ($markerLink) {
            $markerPath = [CATHODE.Scripting.EntityPath]::new([CATHODE.Scripting.ShortGuid[]](@($PathIds)+@($markerLink.linkedEntityID)))
            try { $t = $commandsAsset.Utils.CalculateInstancedPosition($markerPath); $pos = @($t.Item1.X,$t.Item1.Y,$t.Item1.Z) } catch {}
        }
        $script:rows.Add([PSCustomObject]@{
            Level=$Level; Composite=$Composite.name
            Top=if ($PathIds.Count) { $PathIds[0].AsUInt32 } else { 0 }
            Entity=$fn.shortGUID.AsUInt32; Instance=$instance.AsUInt32
            Animation=$anim; Position=$pos
            Path=@($PathIds|ForEach-Object {$_.ToString()})
        })
    }
    foreach ($entity in $Composite.functions_dictionary.Values) {
        $sub = $commandsAsset.GetComposite($entity.function)
        if ($null -ne $sub) {
            Walk-Suspicious $sub (@($PathIds)+@($entity.shortGUID)) (@($Ancestors)+@($Composite.shortGUID.AsUInt32))
        }
    }
}
foreach ($entry in $commandsAsset.EntryPoints) { Walk-Suspicious $entry @() @() }
$rows | ConvertTo-Json -Depth 5 | Set-Content "$PSScriptRoot\..\..\build-ghidra\suspicious_items.json"
Write-Output ('Exported '+$rows.Count+' suspicious-item animation commands for '+$Level)
$rows | Group-Object Animation | ForEach-Object { Write-Output ($_.Name+' x'+$_.Count) }