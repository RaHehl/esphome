from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import light
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    DEVICE_SCHEMA,
    STATUS,
    STATUS_PUBLISHER,
    homematicip_ns,
)
from ..plug import PLUG_SCHEMA, SETTINGS, final_validate_relay, new_plug_settings


def AUTO_LOAD(config: ConfigType | None) -> list[str]:
    return ["switch"] if not config or any(key in config for key in SETTINGS) else []


DEPENDENCIES = ["homematicip"]

HomematicIPLight = homematicip_ns.class_("HomematicIPLight", light.LightOutput)

# The device keeps its state, so there is nothing to restore
CONFIG_SCHEMA = (
    light.light_schema(
        HomematicIPLight, light.LightType.BINARY, default_restore_mode="ALWAYS_OFF"
    )
    .extend(DEVICE_SCHEMA)
    .extend(PLUG_SCHEMA)
)
FINAL_VALIDATE_SCHEMA = final_validate_relay


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    var = await light.new_light(config, device)
    STATUS_PUBLISHER.add(device, parent_ref(var).on_status(STATUS))
    await new_plug_settings(config, device)
