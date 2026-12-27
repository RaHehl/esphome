import esphome.codegen as cg
from tests.testing_helpers import ComponentManifestOverride


def override_manifest(manifest: ComponentManifestOverride) -> None:
    manifest.dependencies = [*manifest.dependencies, "switch"]

    async def to_code_testing(config: object) -> None:
        cg.add_define("HOMEMATICIP_DEVICE_COUNT", 2)
        cg.add_define("USE_SWITCH")
        cg.add_define("USE_HOMEMATICIP_RECORDER")

    manifest.to_code = to_code_testing
