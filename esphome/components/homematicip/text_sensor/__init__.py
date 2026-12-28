from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_CHANNEL, CONF_STATUS, ENTITY_CATEGORY_DIAGNOSTIC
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

CONF_VALVE_STATE = "valve_state"

_SCHEMA = text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC)
CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Optional(CONF_STATUS): _SCHEMA,
            cv.Optional(CONF_VALVE_STATE): _SCHEMA.extend(VALVE_SCHEMA),
        }
    ).extend(DEVICE_SCHEMA),
    cv.has_at_least_one_key(CONF_STATUS, CONF_VALVE_STATE),
)


def _final_validate(config: ConfigType) -> None:
    if CONF_VALVE_STATE in config:
        with cv.prepend_path(CONF_VALVE_STATE):
            final_validate_kind("valve actuator")(config)


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    if status_config := config.get(CONF_STATUS):
        var = parent_ref(await text_sensor.new_text_sensor(status_config))
        is_paired = parent_ref(device).is_paired()
        CONTACT_PUBLISHER.add(
            device, homematicip_ns.publish_connection(var, RSSI, is_paired)
        )
    if valve_config := config.get(CONF_VALVE_STATE):
        var = parent_ref(await text_sensor.new_text_sensor(valve_config))
        value = STATUS.find(6, valve_config[CONF_CHANNEL])
        STATUS_PUBLISHER.add(device, homematicip_ns.publish_valve_state(var, value))
