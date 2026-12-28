"""Tests for the configuration of the homematicip component."""

from collections.abc import Callable
from pathlib import Path
from types import ModuleType

import pytest

from esphome import automation, config_validation as cv
from esphome.components import homematicip
from esphome.components.homematicip import sensor, text_sensor, valve
from esphome.config import Config
from esphome.core import ID
from esphome.cpp_generator import MockObjClass
import esphome.final_validate as fv

KEY = "7E1C93A05BD2468F0E39C7614DB8F225"
MODEL = "bosch-light-control"


@pytest.mark.parametrize(
    ("numbers", "match"),
    [([1, 1], "of its own"), ([0], "at least 1"), ([256], "at most 255"), ([], "")],
)
def test_wrong_numbers_are_refused(numbers: list[int], match: str) -> None:
    devices = [{"number": number, "model": MODEL} for number in numbers]
    with pytest.raises(cv.Invalid, match=match):
        homematicip.CONFIG_SCHEMA({"network_key": KEY, "devices": devices})


def test_the_model_is_required_and_known() -> None:
    with pytest.raises(cv.Invalid, match="model not specified"):
        homematicip.CONFIG_SCHEMA({"network_key": KEY, "devices": [{"number": 1}]})
    devices = [{"number": 1, "model": "HmIP-BROLL"}]
    with pytest.raises(cv.Invalid, match="Unknown value"):
        homematicip.CONFIG_SCHEMA({"network_key": KEY, "devices": devices})


@pytest.mark.parametrize(
    ("model", "options", "cls"),
    [
        (MODEL, {}, homematicip.Device),
        (MODEL, {"on_report": [{"delay": "1s"}]}, homematicip.ReportingDevice),
        ("other", {"on_report": [{"delay": "1s"}]}, homematicip.ReportingDevice),
    ],
)
def test_a_device_with_on_report_can_make_a_report(
    model: str, options: dict, cls: MockObjClass
) -> None:
    device = {"number": 1, "model": model, **options}
    config = homematicip.CONFIG_SCHEMA({"network_key": KEY, "devices": [device]})
    assert config["devices"][0]["id"].type == cls


def test_a_report_needs_somewhere_to_go() -> None:
    with pytest.raises(cv.Invalid, match="required key not provided"):
        homematicip.CONFIG_SCHEMA(
            {"network_key": KEY, "devices": [{"number": 1, "model": "other"}]}
        )
    schema = automation.ACTION_REGISTRY["homematicip.create_report"].schema
    [device_id] = schema("light").values()
    assert device_id.type == homematicip.ReportingDevice


@pytest.mark.parametrize(
    ("link", "match"),
    [
        ({"id": ID("link"), "max_packet_size": 61}, None),
        ({"id": ID("link"), "max_packet_size": 60}, "at least 61"),
        ({"id": ID("link"), "max_packet_size": 61, "addressing": {}}, "no layers"),
        (
            {"id": ID("link"), "max_packet_size": 61, "reliability": {}},
            "no layers",
        ),
        # The id of a peer
        (
            {"id": ID("radio"), "addressing": {"peers": [{"id": ID("link")}]}},
            "no layers",
        ),
    ],
)
def test_the_packet_interface_must_pass_plain_packets(
    link: dict, match: str | None
) -> None:
    token = fv.full_config.set({"packet_interface": [link]})
    try:
        if match is None:
            homematicip.FINAL_VALIDATE_SCHEMA({"packet_interface": ID("link")})
            return
        with pytest.raises(cv.Invalid, match=match):
            homematicip.FINAL_VALIDATE_SCHEMA({"packet_interface": ID("link")})
    finally:
        fv.full_config.reset(token)


@pytest.mark.parametrize("kind", ["relay", "thermostat"])
def test_an_entity_needs_a_device_of_its_kind(kind: str) -> None:
    device_id = ID("light", is_declaration=True, type=homematicip.Device)
    full_config = Config()
    full_config["homematicip"] = {"devices": [{"id": device_id, "model": MODEL}]}
    full_config.declare_ids.append((device_id, ["homematicip", "devices", 0, "id"]))
    token = fv.full_config.set(full_config)
    try:
        config = {"homematicip_device_id": ID("light", type=homematicip.Device)}
        validate = homematicip.final_validate_kind(kind)
        if kind == "relay":
            validate(config)
            return
        with pytest.raises(
            cv.Invalid, match="needs a thermostat, but 'bosch-l"
        ) as error:
            validate(config)
        assert error.value.path == ["homematicip_device_id"]
    finally:
        fv.full_config.reset(token)


# As recorded: the state in channel 1, and the voltage of the battery in channel 0
def test_the_contact_reads_the_right_values(
    generate_main: Callable[[str | Path], str],
    component_config_path: Callable[[str], Path],
) -> None:
    main_cpp = generate_main(component_config_path("contact.yaml"))
    assert ", 257, 1, true);" in main_cpp
    assert "status.find(3, 0), 0, 8, false, 0.1f, 0)" in main_cpp
    assert "status, ::contact->state_channel()))" in main_cpp


# As recorded: the position is a value of type 2, and the state one of type 6
def test_a_valve_reads_its_own_channel(
    generate_main: Callable[[str | Path], str],
    component_config_path: Callable[[str], Path],
) -> None:
    main_cpp = generate_main(component_config_path("valves.yaml"))
    assert ", 592, 1, false);" in main_cpp
    assert "status.find(2, 3))" in main_cpp
    assert "status.find(6, 8))" in main_cpp
    assert "HomematicIPValve(valves, 5);" in main_cpp


@pytest.mark.parametrize(
    ("platform", "key"), [(sensor, "valve_position"), (text_sensor, "valve_state")]
)
def test_a_valve_needs_its_channel(platform: ModuleType, key: str) -> None:
    for options in ({}, {"channel": 0}, {"channel": 9}):
        with pytest.raises(cv.Invalid, match="channel"):
            platform.CONFIG_SCHEMA({key: {"name": "Valve", **options}})
        with pytest.raises(cv.Invalid, match="channel"):
            valve.CONFIG_SCHEMA({"name": "Valve", **options})
