param([string]$Level = 'SCI_HospitalLower')
. "$PSScriptRoot\load_level_assets.ps1" -Level $Level
$targets = @{0x7CB57A4E='g2 Y';0xA2B9B244='g2 X';0x1689338F='g3 Y';0x2A6C6DEB='g3 X';0x0817EACD='g1 X';0x1AD16957='g1 X2';0x3B5D2DE0='g1 X3'}
$items = $commandsAsset.Entries
if ($items -is [System.Collections.IDictionary]) { $items = $items.Values }
foreach ($e in $items) {
  $g = $e.shortGUID.AsUInt32
  if ($targets.ContainsKey($g)) { Write-Output ("ENTRY {0:X8} ({1}) = {2}" -f $g, $targets[$g], $e.name) }
}
foreach ($t in $targets.Keys) {
  try { $c = $commandsAsset.GetComposite([CATHODE.Scripting.ShortGuid]::new([uint32]$t)); if ($c) { Write-Output ("GET {0:X8} = {1}" -f $t, $c.name) } } catch {}
}
Write-Output 'done'
