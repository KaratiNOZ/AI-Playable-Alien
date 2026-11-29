"""Patch an exported mod BML XML: M uses the native ceiling killtrap sweep.

Usage: python dev/patch_vent_ambush.py input.xml output.xml
Export/rebuild with the installed bml tool; this preserves all other mod trees.
"""
import sys
import xml.etree.ElementTree as ET


def patch(root):
    selectors = root.findall(".//Node[@Name='SEL_BACKSTAGE']")
    if len(selectors) != 1:
        raise ValueError("Expected exactly one mod SEL_BACKSTAGE selector")
    branches = selectors[0].find("Connector[@Identifier='GenericChildren']")
    names = ("Alien Backstage Native Ambush", "Alien Backstage Ambush Guarded",
             "Alien Backstage Killtrap")
    gates = [node for node in branches if node.get("In_Game_Menu_Text") in names]
    if len(gates) != 1:
        raise ValueError("Expected exactly one known ambush gate; refusing to change other trees")
    gate = gates[0]
    gate.set("DefaultBehaviour", "False")
    gate.set("In_Game_Menu_Text", "Alien Backstage Killtrap")
    for child in list(gate):
        gate.remove(child)
    connector = ET.SubElement(gate, "Connector", Identifier="ConditionTrue")
    # Do not put ConditionHasKilltrap before this node: Start enables selection.
    ET.SubElement(connector, "Node", Class="LegendPlugin.Nodes.ActionBackstageAreaSweep",
                  BackstageBehaviour="ALLOW_KILLTRAP:1", RequestShutDownSpeed="SST_CRITICAL:2")


if __name__ == "__main__":
    tree = ET.parse(sys.argv[1])
    patch(tree.getroot())
    tree.write(sys.argv[2], encoding="utf-8", xml_declaration=True)
