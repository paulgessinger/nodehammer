from pathlib import Path
import shutil
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from build_example_gallery import GALLERY, PUBLISHED, gallery_page
from check_pages_site import GalleryLinks, check_gallery


def test_docs_gallery_opens_published_detectors():
    html = gallery_page({})
    links = GalleryLinks()
    links.feed(html)
    assert links.tiles == {
        "atlas-phase2-simple": PUBLISHED + "viewers/atlas-phase2-detailed/",
        "CLD_o2_v08-simplified": PUBLISHED + "viewers/CLD_o2_v08-detailed/",
        "IDEA_o2_v01-simplified": PUBLISHED + "viewers/IDEA_o2_v01-detailed/",
        "ALLEGRO_o1_v01-simplified": PUBLISHED + "viewers/ALLEGRO_o1_v01-detailed/",
        "atlas-phase1-simple": PUBLISHED + "viewers/atlas-phase1-detailed/",
        "sphenix-root": PUBLISHED + "viewers/sphenix-root/",
        "odd-simple": PUBLISHED + "odd/",
    }
    assert sorted(links.detectors, key=lambda model: links.detectors[model]["hero"]) == [
        "atlas-phase2-simple", "IDEA_o2_v01-simplified", "CLD_o2_v08-simplified",
        "sphenix-root", "ALLEGRO_o1_v01-simplified", "atlas-phase1-simple", "odd-simple",
    ]
    # The ROOT archive uses centimetres and its GLB uses metres.
    assert links.detectors["sphenix-root"]["unit"] == 0.01
    assert f'href="{PUBLISHED}app/"' in html
    assert 'href="catalog.html"' in html
    assert 'href="overview.html"' in html


def test_runtime_only_gallery_uses_local_app_and_odd():
    html = gallery_page({}, local_runtime=True)
    links = GalleryLinks()
    links.feed(html)
    assert links.tiles["odd-simple"] == "odd/"
    assert links.tiles["sphenix-root"] == PUBLISHED + "viewers/sphenix-root/"
    assert 'href="app/"' in html


def test_partial_gallery_links_only_available_publications(tmp_path):
    results = {"sphenix-root": {}, "atlas-phase2-detailed": {}, "sphenix-gdml": {}}
    html = gallery_page(results)
    links = GalleryLinks()
    links.feed(html)
    assert links.tiles == {
        "atlas-phase2-simple": "viewers/atlas-phase2-detailed/",
        "sphenix-root": "viewers/sphenix-root/",
        "odd-simple": "odd/",
    }
    assert 'href="app/"' in html

    shutil.copytree(GALLERY, tmp_path / "gallery")
    shutil.copytree(GALLERY.parents[1] / "assets", tmp_path / "assets")
    (tmp_path / "index.html").write_text(html, encoding="utf-8")
    for name in ("catalog.html", "overview.html"):
        (tmp_path / name).touch()
    check_gallery(tmp_path, results)

    preview = tmp_path / "gallery/models/odd-simple.glb"
    preview.write_bytes(preview.read_bytes()[:12])
    with pytest.raises(SystemExit, match="incomplete GLB preview"):
        check_gallery(tmp_path, results)
