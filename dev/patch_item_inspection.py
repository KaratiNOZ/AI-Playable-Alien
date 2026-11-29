"""Add the player-controlled entry into the native Suspicious Item tree."""
import sys
import xml.etree.ElementTree as ET


def patch(root):
    selectors = root.findall(".//Node[@Name='SEL_ARROWS']")
    if len(selectors) != 1:
        raise ValueError("Expected one player-controlled Alien selector")
    branches = selectors[0].find("Connector[@Identifier='GenericChildren']")
    label = "Alien Inspect Suspicious Item"
    if any(node.get("In_Game_Menu_Text") == label for node in branches):
        raise ValueError("Suspicious Item gate already present")
    gate = ET.Element("Node", Class="LegendPlugin.Nodes.ConditionDebugMenuLinkTest",
                      DefaultBehaviour="False", In_Game_Menu_Text=label)
    enabled = ET.SubElement(gate, "Connector", Identifier="ConditionTrue")
    sequence = ET.SubElement(enabled, "Node", Class="LegendPlugin.Nodes.SequenceStateless",
                             ChildStateType="CHILD_DEFAULT:0")
    steps = ET.SubElement(sequence, "Connector", Identifier="GenericChildren")
    ET.SubElement(steps, "Node", Class="LegendPlugin.Nodes.ActionSetFrameFlag",
                  FrameFlag="SUSPICIOUS_ITEM_LOW_PRIORITY:0")
    condition = ET.SubElement(steps, "Node", Class="LegendPlugin.Nodes.ConditionShouldProcessSuspiciousItem")
    ready = ET.SubElement(condition, "Connector", Identifier="ConditionTrue")
    ET.SubElement(ready, "Node", Class="Brainiac.Design.Nodes.ReferencedBehavior",
                  ReferenceFilename="alien_suspicious_item_common.xml")
    branches.insert(0, gate)


if __name__ == "__main__":
    tree = ET.parse(sys.argv[1])
    patch(tree.getroot())
    tree.write(sys.argv[2], encoding="utf-8", xml_declaration=True)
