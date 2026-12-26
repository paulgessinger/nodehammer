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


def test_jive_endcap_and_hit_links():
    xml = """<Event runNumber="3" eventNumber="8">
    <Track count="2"><numPolyline>2 2</numPolyline>
    <polylineX>1 2 3 4</polylineX><polylineY>0 0 0 0</polylineY>
    <polylineZ>1 2 3 4</polylineZ><numHits>3 0</numHits>
    <hits>9007199254740993 11 12</hits>
    </Track>
    <TRT count="2"><phi>0 1.5707963267948966</phi><rhoz>-250 210</rhoz>
    <sub>0 3</sub><driftR>0.15 0</driftR><id>12 9007199254740993</id></TRT>
    <S3D count="1"><x>0</x><y>0</y><z>0</z><id>11</id></S3D>
    </Event>"""
    result = nh.from_jive_xml(xml)
    assert [d.code for d in result.diags] == ["NH1415"]
    payload = nh.to_phoenix_json(result.events)
    event = json.loads(payload)["3/8"]
    hits = event["Hits"]["TRT (endcap projection)"]
    assert hits[0]["pos"] == [810, 0, -2500]
    assert hits[0]["nodehammerDriftCircle"] == {"axis": [1, 0, 0], "radius": 1.5}
    assert hits[1]["pos"] == pytest.approx([0, 810, 2100])
    assert hits[1]["nodehammerDriftCircle"]["axis"] == pytest.approx([0, 1, 0])
    first, second = event["Tracks"]["Track"]
    assert first["nodehammerHitLinks"] == [
        "TRT (endcap projection):1",
        "S3D:0",
        "TRT (endcap projection):0",
    ]
    assert second["nodehammerHitLinks"] == []
    assert nh.to_phoenix_json(nh.from_event_data(payload, "phoenix").events) == payload
