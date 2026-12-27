from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_OPENING,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    DEVICE_SCHEMA,
    STATUS,
    STATUS_PUBLISHER,
    final_validate_kind,
    homematicip_ns,
)

DEPENDENCIES = ["homematicip"]

CONF_LOW_BATTERY = "low_battery"
CONF_OPENING = "opening"

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Optional(CONF_OPENING): binary_sensor.binary_sensor_schema(
                device_class=DEVICE_CLASS_OPENING
            ),
            cv.Optional(CONF_LOW_BATTERY): binary_sensor.binary_sensor_schema(
                device_class=DEVICE_CLASS_BATTERY,
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            ),
        }
    ).extend(DEVICE_SCHEMA),
    cv.has_at_least_one_key(CONF_OPENING, CONF_LOW_BATTERY),
)
FINAL_VALIDATE_SCHEMA = final_validate_kind("door/window contact")


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    sensors = binary_sensor.sub_binary_sensors(config)
    if (var := await sensors(CONF_OPENING, None)) is not None:
        channel = parent_ref(device).state_channel()
        STATUS_PUBLISHER.add(
            device, homematicip_ns.publish_opening(parent_ref(var), STATUS, channel)
        )
    if (var := await sensors(CONF_LOW_BATTERY, None)) is not None:
        STATUS_PUBLISHER.add(
            device, homematicip_ns.publish_low_battery(parent_ref(var), STATUS)
        )
