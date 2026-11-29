"""Add a manual entry into the game's systematic-search job driver."""
import sys
import xml.etree.ElementTree as ET


def patch(root):
    selectors = root.findall(".//Node[@Name='SEL_ARROWS']")
    if len(selectors) != 1:
        raise ValueError("Expected one player-controlled Alien selector")
    branches = selectors[0].find("Connector[@Identifier='GenericChildren']")
    label = "Alien Inspect Locker"
    if any(node.get("In_Game_Menu_Text") == label for node in branches):
        raise ValueError("Locker inspection gate already present")
    gate = ET.Element("Node", Class="LegendPlugin.Nodes.ConditionDebugMenuLinkTest",
                      DefaultBehaviour="False", In_Game_Menu_Text=label)
    ready = ET.SubElement(gate, "Connector", Identifier="ConditionTrue")
    # C++ opens the gate only with a registered role and a specific forced task.
    ET.SubElement(ready, "Node", Class="LegendPlugin.Nodes.ActionPerformRole",
                  QueryID="3", RoleType="SYSTEMATIC_SEARCH:2", RequestShutDownSpeed="SST_CRITICAL:2")
    branches.insert(0, gate)


if __name__ == "__main__":
    tree = ET.parse(sys.argv[1])
    patch(tree.getroot())
    tree.write(sys.argv[2], encoding="utf-8", xml_declaration=True)
