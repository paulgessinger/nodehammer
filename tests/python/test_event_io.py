"""Shared event registry, JiveXML import and Phoenix conversion."""

import json

import pytest

import nodehammer as nh


def test_event_readers():
    readers = {reader.name: reader for reader in nh.event_read_formats()}
    assert readers["jivexml"].extension == ".xml"
    assert readers["phoenix"].configurable_energy
    assert not readers["edm4hep"].configurable_energy
    xml = """<Event runNumber="07" eventNumber="42">
    <S3D count="1"><x>0</x><y>1.5</y><z>-1</z></S3D>
    <TRT count="1"/></Event>"""
    events, diagnostics = nh.from_event_data(xml, "jivexml")
    assert [d.code for d in diagnostics] == ["NH1415"]
    scene = events[0]
    assert scene.valid and scene.run_number == "07" and scene.event_number == "42"
    assert scene.key == nh.from_jive_xml(xml).events[0].key == "07/42"
    payload = nh.to_phoenix_json(events)
    assert payload == nh.to_phoenix_json(scene)
    assert json.loads(payload)["07/42"]["Hits"]["S3D"][0]["pos"] == [0, 15, -10]
    assert nh.from_event_data(payload, "phoenix").events[0].key == scene.key


def test_event_errors():
    with pytest.raises(nh.Error) as exc:
        nh.from_jive_xml("<Event>")
    assert exc.value.code == "NH1414"
    with pytest.raises(nh.Error):
        nh.from_event_data("<Event/>", "jivexml", energy_to_gev=0.001)
    with pytest.raises(nh.Error):
        nh.from_event_data("", "unknown")


def test_barrel_drift_projection():
    xml = """<Event runNumber="3" eventNumber="7">
    <TRT count="3"><phi>0 0 0</phi><rhoz>61 62 250</rhoz>
    <sub>1 2 3</sub><driftR>0.15 0 0.02</driftR><id>11 12 13</id></TRT></Event>"""
    result = nh.from_jive_xml(xml)
    payload = nh.to_phoenix_json(result.events)
    hits = json.loads(payload)["3/7"]["Hits"]["TRT (XY projection)"]
    assert len(hits) == 2
    assert hits[0]["pos"] == [610, 0, 0]
    assert hits[0]["nodehammerDriftCircle"]["radius"] == 1.5
    assert hits[1]["nodehammerDriftCircle"]["radius"] == 0
    assert nh.to_phoenix_json(nh.from_event_data(payload, "phoenix").events) == payload
    assert len(result.diags) == 2
