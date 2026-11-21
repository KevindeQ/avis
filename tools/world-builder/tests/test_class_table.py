import copy

import pytest
import yaml

from avis_world.class_table import ClassTableError, default_class_table_path, load_class_table, parse_class_table

# 04a §5's table.
EXPECTED_GROUPS = {
    "driving_surface": ["road", "parking"],
    "other_ground": ["sidewalk", "kerb", "terrain", "rail_track"],
    "structure": ["building", "wall", "fence", "guard_rail", "bridge", "tunnel"],
    "street_furniture": ["pole", "traffic_sign", "traffic_light", "other_static_object"],
    "vegetation": ["vegetation"],
    "movable": ["car", "truck", "bus", "van", "caravan", "trailer", "motorcycle", "bicycle", "person", "rider"],
    "fallback": ["unknown"],
}
EXPECTED_FRICTION = {"road": 0.8, "parking": 0.8, "sidewalk": 0.7, "kerb": 0.7, "terrain": 0.5, "rail_track": 0.4, "unknown": 0.7}


@pytest.fixture(scope="module")
def table():
    return load_class_table()


def test_every_class_of_the_design_is_there_with_its_flags(table):
    for group, names in EXPECTED_GROUPS.items():
        for name in names:
            info = table.get(name)
            assert info.group == group
            assert info.ground == (group in ("driving_surface", "other_ground"))
            assert info.drivable == (group == "driving_surface")
            assert info.movable == (group == "movable")
    assert len(table.classes) == sum(len(names) for names in EXPECTED_GROUPS.values())
    for name, friction in EXPECTED_FRICTION.items():
        assert table.get(name).default_friction == friction


def test_the_table_has_a_version_and_the_slope_limit(table):
    assert table.version == 1
    assert table.slope_limit_deg == 30.0


def test_lookups_by_id_and_name_agree(table):
    for info in table.classes:
        assert table.find(info.id) is info
        assert table.find_name(info.name) is info
    assert table.find(255) is None
    assert table.find_name("dragon") is None
    with pytest.raises(KeyError):
        table.get("dragon")


def test_steep_ground_is_an_obstacle(table):
    kerb = table.id_of("kerb")
    assert table.is_obstacle(kerb, face_slope_deg=45.0)
    assert not table.is_obstacle(kerb, face_slope_deg=5.0)
    assert not table.is_obstacle(kerb, face_slope_deg=30.0)
    assert table.is_obstacle(table.id_of("wall"), face_slope_deg=0.0)
    assert table.is_drivable(table.id_of("road"))
    assert not table.is_drivable(table.id_of("sidewalk"))


def _document():
    with open(default_class_table_path(), encoding="utf-8") as file:
        return yaml.safe_load(file)


@pytest.mark.parametrize(
    "change",
    [
        lambda document: document["classes"].append(dict(document["classes"][1], name="road_copy")),
        lambda document: document["classes"].append(dict(document["classes"][1], id=200)),
        lambda document: document["classes"][1].update(drivable=True, ground=False),
        lambda document: document["classes"][1].update(group="dragons"),
        lambda document: document["classes"][1].update(id=256),
        lambda document: document["classes"][1].update(colour="grey"),
        lambda document: document["classes"][1].pop("default_reflectivity"),
        lambda document: document["classes"][1].update(default_friction=None),
        lambda document: document.update(slope_limit_deg=95.0),
    ],
)
def test_invalid_tables_are_rejected(change):
    document = copy.deepcopy(_document())
    change(document)
    with pytest.raises(ClassTableError):
        parse_class_table(document)
