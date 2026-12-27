from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import button, cover, number, switch
import esphome.config_validation as cv
from esphome.const import (
    CONF_INITIAL_VALUE,
    DEVICE_CLASS_DURATION,
    DEVICE_CLASS_SHUTTER,
    ENTITY_CATEGORY_CONFIG,
    UNIT_SECOND,
)
from esphome.types import ConfigType

from .. import (
    CONF_HOMEMATICIP_DEVICE_ID,
    DEVICE_SCHEMA,
    SETTING_PUBLISHER,
    SETTING_SCHEMA,
    SETTING_VALUE,
    STATUS,
    STATUS_PUBLISHER,
    final_validate_kind,
    homematicip_ns,
    new_setting,
)

AUTO_LOAD = ["button", "number", "switch"]
DEPENDENCIES = ["homematicip"]

CONF_AUTOMATIC_REACTION = "automatic_reaction"
CONF_CALIBRATE = "calibrate"
CONF_END_POSITION_DETECTION = "end_position_detection"
CONF_REACTION_DELAY = "reaction_delay"
CONF_RUNNING_TIME_DOWN = "running_time_down"
CONF_RUNNING_TIME_UP = "running_time_up"

# Channel, list, index and size of each setting
RUNNING_TIMES = {
    CONF_RUNNING_TIME_DOWN: (3, 1, 0x9D, 2),
    CONF_RUNNING_TIME_UP: (3, 1, 0x9F, 2),
}
# How the shutter finds out that it stopped: whether it measures the current, and how long the motor needs to start
REACTION = (3, 1, 0xB0, 1)
SWITCHES = (CONF_AUTOMATIC_REACTION, CONF_END_POSITION_DETECTION)

HomematicIPCover = homematicip_ns.class_("HomematicIPCover", cover.Cover)


def _seconds_schema() -> cv.Schema:
    return number.number_schema(
        number.ApplyNumber,
        device_class=DEVICE_CLASS_DURATION,
        entity_category=ENTITY_CATEGORY_CONFIG,
        unit_of_measurement=UNIT_SECOND,
    )


CONFIG_SCHEMA = (
    cover.cover_schema(HomematicIPCover, device_class=DEVICE_CLASS_SHUTTER)
    .extend(DEVICE_SCHEMA)
    .extend(SETTING_SCHEMA)
    .extend(
        {
            # Without them, the device does not know its position
            **{
                cv.Required(key): _seconds_schema()
                .extend(SETTING_SCHEMA)
                .extend({cv.Required(CONF_INITIAL_VALUE): cv.float_range(1, 300)})
                for key in RUNNING_TIMES
            },
            cv.Optional(CONF_REACTION_DELAY): _seconds_schema(),
            **{
                cv.Optional(key): switch.switch_schema(
                    switch.ApplySwitch,
                    default_restore_mode="DISABLED",
                    entity_category=ENTITY_CATEGORY_CONFIG,
                )
                for key in SWITCHES
            },
            cv.Optional(CONF_CALIBRATE): button.button_schema(
                button.ApplyButton, entity_category=ENTITY_CATEGORY_CONFIG
            ),
        }
    )
)
FINAL_VALIDATE_SCHEMA = final_validate_kind("shutter")


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    # The device keeps its state, so there is nothing to restore
    var = await cover.new_cover(config, device, preferences=False)
    STATUS_PUBLISHER.add(device, parent_ref(var).on_status(STATUS))
    await button.sub_buttons(config, parent=var)(
        CONF_CALIBRATE, None, apply="calibrate()"
    )
    # None of these publish, as the device confirms the new value
    for key, address in RUNNING_TIMES.items():
        setting = new_setting(config[key], device, *address)
        initial = homematicip_ns.encode_time(config[key][CONF_INITIAL_VALUE])
        cg.add(setting.set_initial(initial))
        var = await number.sub_numbers(config, parent=setting)(
            key,
            None,
            apply=f"set({homematicip_ns.encode_time}(value))",
            min_value=1,
            max_value=300,
            step=0.1,
        )
        time = homematicip_ns.decode_time(SETTING_VALUE)
        SETTING_PUBLISHER.add(setting, parent_ref(var).publish_state(time))
    setting = new_setting(config, device, *REACTION)
    cg.add(setting.set_initial(homematicip_ns.DEFAULT_REACTION))
    var = await number.sub_numbers(config, parent=setting)(
        CONF_REACTION_DELAY,
        None,
        apply=f"set_bits({homematicip_ns.REACTION_MASK}, lroundf(value * 10))",
        min_value=0,
        max_value=12.6,
        step=0.1,
    )
    if var is not None:
        delay = homematicip_ns.decode_reaction_delay(SETTING_VALUE)
        SETTING_PUBLISHER.add(setting, parent_ref(var).publish_state(delay))
    switches = switch.sub_switches(config, parent=setting)
    var = await switches(
        CONF_AUTOMATIC_REACTION,
        None,
        apply=f"set_bits({homematicip_ns.REACTION_MASK}, "
        f"state ? {homematicip_ns.REACTION_AUTOMATIC} : {homematicip_ns.REACTION_MANUAL})",
    )
    if var is not None:
        is_automatic = (
            SETTING_VALUE & homematicip_ns.REACTION_MASK
        ) == homematicip_ns.REACTION_AUTOMATIC
        SETTING_PUBLISHER.add(setting, parent_ref(var).publish_state(is_automatic))
    var = await switches(
        CONF_END_POSITION_DETECTION,
        None,
        apply=f"set_bits({homematicip_ns.DETECTS_END_POSITION}, state ? {homematicip_ns.DETECTS_END_POSITION} : 0)",
    )
    if var is not None:
        is_detected = (SETTING_VALUE & homematicip_ns.DETECTS_END_POSITION) != 0
        SETTING_PUBLISHER.add(setting, parent_ref(var).publish_state(is_detected))
