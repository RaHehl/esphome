"""Settings of a device that are switches, and those of a plug for the platforms that can switch it."""

from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import switch
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_CONFIG
from esphome.types import ConfigType

from . import (
    MODELS,
    SETTING_PUBLISHER,
    SETTING_SCHEMA,
    SETTING_VALUE,
    final_model,
    final_validate_kind,
    new_setting,
)

CONF_ON_AFTER_POWER_FAILURE = "on_after_power_failure"

# Channel, list, index and size of each setting, and its value for on
SETTINGS = {
    CONF_ON_AFTER_POWER_FAILURE: ((3, 1, 145, 1), 2),
}
SETTING_SWITCH_SCHEMA = switch.switch_schema(
    switch.ApplySwitch,
    default_restore_mode="DISABLED",
    entity_category=ENTITY_CATEGORY_CONFIG,
).extend(SETTING_SCHEMA)
PLUG_SCHEMA = {cv.Optional(key): SETTING_SWITCH_SCHEMA for key in SETTINGS}


def final_validate_relay(config: ConfigType) -> None:
    final_validate_kind("relay")(config)
    model = final_model(config)
    for key in SETTINGS:
        if key in config and not MODELS[model].is_plug:
            raise cv.Invalid(f"'{model}' does not have this setting", path=[key])


async def new_setting_switch(
    config: ConfigType,
    key: str,
    device: cg.MockObj,
    address: tuple[int, ...],
    value_on: int = 1,
) -> None:
    if (setting_config := config.get(key)) is None:
        return
    setting = new_setting(setting_config, device, *address)
    # It does not publish, as the device confirms the new value
    var = await switch.sub_switches(config, parent=setting)(
        key, None, apply=f"set(state ? {value_on} : 0)"
    )
    SETTING_PUBLISHER.add(setting, parent_ref(var).publish_state(SETTING_VALUE != 0))


async def new_plug_settings(config: ConfigType, device: cg.MockObj) -> None:
    for key, (address, value_on) in SETTINGS.items():
        await new_setting_switch(config, key, device, address, value_on)
