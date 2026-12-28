from esphome.automation import parent_ref
import esphome.codegen as cg
from esphome.components import event
import esphome.config_validation as cv
from esphome.const import CONF_CHANNEL, DEVICE_CLASS_BUTTON
from esphome.types import ConfigType

from .. import (
    BUTTON_PUBLISHER,
    CONF_HOMEMATICIP_DEVICE_ID,
    DEVICE_SCHEMA,
    MODELS,
    final_model,
    final_validate_kind,
    homematicip_ns,
)

DEPENDENCIES = ["homematicip"]

CONFIG_SCHEMA = (
    event.event_schema(event.Event, device_class=DEVICE_CLASS_BUTTON)
    .extend(DEVICE_SCHEMA)
    .extend({cv.Required(CONF_CHANNEL): cv.int_range(min=1, max=2)})
)


def _final_validate(config: ConfigType) -> None:
    final_validate_kind("relay")(config)
    if config[CONF_CHANNEL] >= MODELS[model := final_model(config)].channel:
        raise cv.Invalid(f"'{model}' does not have this button", path=[CONF_CHANNEL])


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    device = await cg.get_variable(config[CONF_HOMEMATICIP_DEVICE_ID])
    var = await event.new_event(config, event_types=["press", "long_press"])
    cg.add(device.add_button(config[CONF_CHANNEL]))
    BUTTON_PUBLISHER.add(
        device,
        homematicip_ns.trigger_button(
            parent_ref(var),
            config[CONF_CHANNEL],
            BUTTON_PUBLISHER.param("channel"),
            BUTTON_PUBLISHER.param("is_long"),
        ),
    )
