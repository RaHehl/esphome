from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_STATUS, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    CONTACT_PUBLISHER,
    DEVICE_SCHEMA,
    RSSI,
    homematicip_ns,
)

DEPENDENCIES = ["homematicip"]

CONFIG_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_STATUS): text_sensor.text_sensor_schema(
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC
        ),
    }
).extend(DEVICE_SCHEMA)


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    var = parent_ref(await text_sensor.new_text_sensor(config[CONF_STATUS]))
    CONTACT_PUBLISHER.add(
        device,
        homematicip_ns.publish_connection(var, RSSI, parent_ref(device).is_paired()),
    )
