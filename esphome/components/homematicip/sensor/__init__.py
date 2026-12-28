from dataclasses import dataclass
from typing import Any

from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_BATTERY_VOLTAGE,
    CONF_CHANNEL,
    CONF_CURRENT,
    CONF_ENERGY,
    CONF_FREQUENCY,
    CONF_HUMIDITY,
    CONF_POWER,
    CONF_SIGNAL_STRENGTH,
    CONF_TEMPERATURE,
    CONF_VOLTAGE,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    CONTACT_PUBLISHER,
    DEVICE_SCHEMA,
    RSSI,
    STATUS,
    STATUS_PUBLISHER,
    VALVE_SCHEMA,
    final_validate_kind,
    homematicip_ns,
)

DEPENDENCIES = ["homematicip"]

CONF_DEMAND = "demand"
CONF_VALVE_POSITION = "valve_position"


@dataclass(frozen=True, kw_only=True)
class _Reading:
    """A number in a status: the type of the value and its channel, counted from the one that reports the state, and its
    bits, counted from the start of the value.
    """

    kind: str
    schema: cv.Schema
    type: int
    channel: int
    first_bit: int
    bits: int
    step: float
    is_signed: bool = False
    offset: float = 0


def _meter(sensor_kind: sensor.SensorKind, decimals: int, **kwargs: Any) -> _Reading:
    schema = sensor.sensor_schema(kind=sensor_kind, accuracy_decimals=decimals)
    return _Reading(kind="relay", schema=schema, type=9, channel=4, **kwargs)


READINGS = {
    CONF_ENERGY: _meter(sensor.ENERGY_WH, 1, first_bit=0, bits=24, step=0.1),
    CONF_POWER: _meter(sensor.POWER, 2, first_bit=24, bits=16, step=0.01),
    CONF_CURRENT: _meter(sensor.CURRENT, 3, first_bit=40, bits=16, step=0.001),
    CONF_VOLTAGE: _meter(sensor.VOLTAGE, 1, first_bit=56, bits=12, step=0.1),
    CONF_FREQUENCY: _meter(
        sensor.FREQUENCY, 2, first_bit=68, bits=12, step=0.01, is_signed=True, offset=50
    ),
    CONF_BATTERY_VOLTAGE: _Reading(
        kind="door/window contact",
        schema=sensor.sensor_schema(
            kind=sensor.VOLTAGE,
            accuracy_decimals=1,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        type=3,
        channel=-1,
        first_bit=0,
        bits=8,
        step=0.1,
    ),
    CONF_TEMPERATURE: _Reading(
        kind="thermostat",
        schema=sensor.sensor_schema(kind=sensor.TEMPERATURE),
        type=1,
        channel=0,
        first_bit=0,
        bits=16,
        step=0.1,
        is_signed=True,
    ),
    CONF_HUMIDITY: _Reading(
        kind="thermostat",
        schema=sensor.sensor_schema(kind=sensor.HUMIDITY, accuracy_decimals=0),
        type=1,
        channel=0,
        first_bit=16,
        bits=8,
        step=1,
    ),
    CONF_DEMAND: _Reading(
        kind="thermostat",
        schema=sensor.sensor_schema(kind=sensor.PERCENT),
        type=2,
        channel=7,
        first_bit=0,
        bits=8,
        step=0.5,
    ),
}

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Optional(CONF_SIGNAL_STRENGTH): sensor.sensor_schema(
                kind=sensor.SIGNAL_STRENGTH, entity_category=ENTITY_CATEGORY_DIAGNOSTIC
            ),
            **{cv.Optional(key): reading.schema for key, reading in READINGS.items()},
            cv.Optional(CONF_VALVE_POSITION): sensor.sensor_schema(
                kind=sensor.PERCENT
            ).extend(VALVE_SCHEMA),
        }
    ).extend(DEVICE_SCHEMA),
    cv.has_at_least_one_key(CONF_SIGNAL_STRENGTH, *READINGS, CONF_VALVE_POSITION),
)


def _final_validate(config: ConfigType) -> None:
    kinds = {key: reading.kind for key, reading in READINGS.items()}
    for key, kind in (kinds | {CONF_VALVE_POSITION: "valve actuator"}).items():
        if key in config:
            with cv.prepend_path(key):
                final_validate_kind(kind)(config)


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    sensors = sensor.sub_sensors(config)
    if (var := await sensors(CONF_SIGNAL_STRENGTH, None)) is not None:
        CONTACT_PUBLISHER.add(device, parent_ref(var).publish_state(RSSI))
    for key, reading in READINGS.items():
        if (var := await sensors(key, None)) is None:
            continue
        channel = cg.RawExpression(f"{device.state_channel()} + {reading.channel}")
        if (
            reading.kind == "relay"
        ):  # An answer about the relay does not include the meter
            cg.add(device.add_status_channel(channel))
        value = STATUS.find(reading.type, channel)
        STATUS_PUBLISHER.add(
            device,
            homematicip_ns.publish_number(
                parent_ref(var),
                value,
                reading.first_bit,
                reading.bits,
                reading.is_signed,
                reading.step,
                reading.offset,
            ),
        )
    if (var := await sensors(CONF_VALVE_POSITION, None)) is not None:
        value = STATUS.find(2, config[CONF_VALVE_POSITION][CONF_CHANNEL])
        STATUS_PUBLISHER.add(
            device, homematicip_ns.publish_valve_position(parent_ref(var), value)
        )
