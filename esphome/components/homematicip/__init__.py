"""An access point for Homematic IP devices, which are paired with the key on their label."""

from collections.abc import Callable
from dataclasses import dataclass
import hmac

from esphome import automation, preferences
import esphome.codegen as cg
from esphome.components import time
from esphome.components.packet_interface import (
    CONF_MAX_PACKET_SIZE,
    CONF_PACKET_INTERFACE,
    PacketInterface,
    interface_has_layer,
    interface_layers,
)
from esphome.components.packet_interface.layers import CONF_ADDRESSING, STACK_ORDER
import esphome.config_validation as cv
from esphome.const import (
    CONF_CHANNEL,
    CONF_CODE,
    CONF_DEVICES,
    CONF_ID,
    CONF_MODEL,
    CONF_NUMBER,
    CONF_TIME_ID,
)
from esphome.core import HexInt
import esphome.final_validate as fv
from esphome.types import ConfigType

AUTO_LOAD = ["aes_ccm"]
CODEOWNERS = ["@RaHehl"]
DEPENDENCIES = ["packet_interface", "time"]
DOMAIN = "homematicip"

CONF_HOMEMATICIP_DEVICE_ID = "homematicip_device_id"
CONF_NETWORK_KEY = "network_key"
CONF_ON_REPORT = "on_report"
CONF_SETTING_ID = "setting_id"

MAX_DEVICES = 255
MAX_PACKET_SIZE = 61


@dataclass(frozen=True)
class _Model:
    kind: str  # An entity works with all models of its kind
    type: int  # The log shows it when a device asks to be paired
    channel: int  # Reports the state. The next one takes the commands, those before it are the buttons.
    is_sleeping: bool = False  # Only listens for a moment after it sent something
    is_plug: bool = False


# To add a model, see in the verbose log what the device sends
MODELS = {
    "bosch-room-thermostat": _Model("thermostat", 397, 1),
    "bosch-light-control": _Model("relay", 355, 3),
    "bosch-smart-plug": _Model("relay", 273, 2, is_plug=True),
    "bosch-shutter-control": _Model("shutter", 354, 3),
    "bosch-door-window-contact": _Model(
        "door/window contact", 257, 1, is_sleeping=True
    ),
    "hmip-falmot-c8": _Model("valve actuator", 592, 1),
}

# Any device can be paired as this one, and it makes a report that helps to add a model. As its channels are not known,
# the hub does not ask for its state.
OTHER = "other"
MODELS[OTHER] = _Model("device of an unknown model", 0, 0, is_sleeping=True)

homematicip_ns = cg.esphome_ns.namespace("homematicip")
HomematicIP = homematicip_ns.class_("HomematicIP", cg.Component)
Device = homematicip_ns.class_("Device")
ReportingDevice = homematicip_ns.class_("ReportingDevice", Device)
Setting = homematicip_ns.class_("Setting")
Status = homematicip_ns.struct("Status")

DEVICE_SCHEMA = {cv.GenerateID(CONF_HOMEMATICIP_DEVICE_ID): cv.use_id(Device)}
STATUS_PUBLISHER = cg.HubFunction("status", cg.bool_, [(Status.const_ref(), "status")])
STATUS = STATUS_PUBLISHER.param("status")
CONTACT_PUBLISHER = cg.HubFunction("contact", cg.void, [(cg.float_, "rssi")])
RSSI = CONTACT_PUBLISHER.param("rssi")
BUTTON_PUBLISHER = cg.HubFunction(
    "button", cg.void, [(cg.uint8, "channel"), (cg.bool_, "is_long")]
)
# Entities of a setting add a call that takes its value
SETTING_PUBLISHER = cg.HubFunction("value", cg.void, [(cg.uint16, "value")])
SETTING_VALUE = SETTING_PUBLISHER.param("value")
_register_device = cg.slot_list("HOMEMATICIP_DEVICE_COUNT", "register_device", DOMAIN)


def final_model(config: ConfigType) -> str:
    """The model of the device that an entity belongs to, for final validation."""
    return fv.get_declaring_config(config[CONF_HOMEMATICIP_DEVICE_ID])[CONF_MODEL]


def final_validate_kind(kind: str) -> Callable[[ConfigType], None]:
    """Final validation for an entity that needs a device of this kind."""

    def validate(config: ConfigType) -> None:
        model = final_model(config)
        if MODELS[model].kind != kind:
            raise cv.Invalid(
                f"This needs a {kind}, but '{model}' is a {MODELS[model].kind}",
                path=[CONF_HOMEMATICIP_DEVICE_ID],
            )

    return validate


# One device moves several valves, each in a channel of its own
VALVE_SCHEMA = {cv.Required(CONF_CHANNEL): cv.int_range(1, 8)}
SETTING_SCHEMA = {cv.GenerateID(CONF_SETTING_ID): cv.declare_id(Setting)}


def new_setting(config: ConfigType, device: cg.MockObj, *address: int) -> cg.MockObj:
    """Create a setting. The address is its channel, list, index and size in bytes."""
    return cg.new_Pvariable(config[CONF_SETTING_ID], device, *address)


def _validate_unique(devices: list[ConfigType]) -> list[ConfigType]:
    if len({device[CONF_NUMBER] for device in devices}) < len(devices):
        raise cv.Invalid("Each device needs a number of its own")
    return devices


def _set_class(device: ConfigType) -> ConfigType:
    if CONF_ON_REPORT in device:
        device[CONF_ID].type = ReportingDevice
    return device


def _device_schema(on_report: cv.Marker) -> Callable[[ConfigType], ConfigType]:
    return cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.declare_id(Device),
                cv.Required(CONF_NUMBER): cv.int_range(1, MAX_DEVICES),
                on_report: automation.validate_automation(single=True),
            }
        ),
        _set_class,
    )


_DEVICE_SCHEMAS = dict.fromkeys(MODELS, _device_schema(cv.Optional(CONF_ON_REPORT))) | {
    OTHER: _device_schema(cv.Required(CONF_ON_REPORT))
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(HomematicIP),
        cv.GenerateID(CONF_PACKET_INTERFACE): cv.use_id(PacketInterface),
        cv.GenerateID(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
        cv.Required(CONF_NETWORK_KEY): cv.bind_key(name="Network key"),
        cv.Required(CONF_DEVICES): cv.All(
            cv.ensure_list(
                cv.typed_schema(_DEVICE_SCHEMAS, key=CONF_MODEL, lower=True)
            ),
            cv.Length(min=1),
            _validate_unique,
        ),
    }
).extend(cv.COMPONENT_SCHEMA)


def _final_validate(config: ConfigType) -> None:
    interface = config[CONF_PACKET_INTERFACE]
    layers = (CONF_ADDRESSING, *(kind.key for kind in STACK_ORDER))
    # The id can also be that of an addressing peer, which has no size
    size = interface_layers(interface).get(CONF_MAX_PACKET_SIZE, 0)
    has_layer = any(interface_has_layer(interface, layer) for layer in layers)
    if has_layer or size < MAX_PACKET_SIZE:
        raise cv.Invalid(
            f"Homematic IP needs a '{CONF_MAX_PACKET_SIZE}' of at least {MAX_PACKET_SIZE} and no layers such as '{CONF_ADDRESSING}'",
            path=[CONF_PACKET_INTERFACE],
        )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    interface = await cg.get_variable(config[CONF_PACKET_INTERFACE])
    clock = await cg.get_variable(config[CONF_TIME_ID])
    network_key = bytes.fromhex(config[CONF_NETWORK_KEY])
    # Depends only on the configuration, so that a new board can replace a broken one. Those from 0xF00000 are for groups.
    digest = hmac.digest(network_key, b"access point", "sha256")
    address = int.from_bytes(digest[:4], "big") % (0xF00000 - MAX_DEVICES - 1) + 1
    hub = await cg.new_component(
        config, interface, clock, HexInt(address), cg.ArrayInitializer(*network_key)
    )
    preferences.reserve_preferences(1, 4, in_flash=True)
    for device in config[CONF_DEVICES]:
        model = MODELS[device[CONF_MODEL]]
        var = cg.new_Pvariable(
            device[CONF_ID],
            HexInt(address + device[CONF_NUMBER]),
            model.type,
            model.channel,
            model.is_sleeping,
        )
        cg.add(_register_device(hub, var))
        if CONF_ON_REPORT in device:
            cg.add_define("USE_HOMEMATICIP_RECORDER")
            args = [(cg.std_string, "x")]
            callback = await automation.build_trigger_callback(
                args, device[CONF_ON_REPORT], params=args
            )
            cg.add(var.set_on_report(callback))


automation.register_apply_action(
    "homematicip.pair",
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(HomematicIP),
            cv.Required(CONF_NUMBER): cv.templatable(cv.int_range(1, MAX_DEVICES)),
            cv.Required(CONF_CODE): cv.templatable(cv.sensitive(cv.string_strict)),
        }
    ),
    automation.ApplyCall(
        "pair({}, {})", ((CONF_NUMBER, cg.uint32), (CONF_CODE, cg.std_string))
    ),
)

automation.register_apply_action(
    "homematicip.unpair",
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(HomematicIP),
            cv.Required(CONF_NUMBER): cv.templatable(cv.int_range(1, MAX_DEVICES)),
        }
    ),
    automation.ApplyCall("unpair({})", ((CONF_NUMBER, cg.uint32),)),
)

automation.register_apply_action(
    "homematicip.create_report",
    automation.maybe_simple_id({cv.Required(CONF_ID): cv.use_id(ReportingDevice)}),
    automation.ApplyCall("create_report()"),
)
