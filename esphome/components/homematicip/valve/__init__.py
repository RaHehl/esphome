from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import valve
from esphome.const import CONF_CHANNEL
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    DEVICE_SCHEMA,
    STATUS,
    STATUS_PUBLISHER,
    VALVE_SCHEMA,
    final_validate_kind,
    homematicip_ns,
)

DEPENDENCIES = ["homematicip"]

HomematicIPValve = homematicip_ns.class_("HomematicIPValve", valve.Valve)

CONFIG_SCHEMA = (
    valve.valve_schema(HomematicIPValve).extend(DEVICE_SCHEMA).extend(VALVE_SCHEMA)
)
FINAL_VALIDATE_SCHEMA = final_validate_kind("valve actuator")


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    # The device keeps its state, so there is nothing to restore
    var = await valve.new_valve(config, device, config[CONF_CHANNEL], preferences=False)
    STATUS_PUBLISHER.add(device, parent_ref(var).on_status(STATUS))
