# PlatformIO runs this script when a project uses this repository as a library
# (see library.json). It does three things:
#
# 1. Gives every libxm option a default, unless the project's build_flags
#    already define it. libxm takes all its options as compiler definitions.
#    The defaults are the ones fastmix/tools/build.sh uses, so that a flash
#    image made by fastmix/tools/pack.sh with its default settings matches.
# 2. Generates xm.h from src/xm.h.in into the build folder. Upstream generates
#    it with CMake.
# 3. Adds the folders the library's own files need to its include path.
import os
Import("env")

DEFAULTS = {
    "XM_SAMPLE_TYPE": "int16_t",
    "XM_LINEAR_INTERPOLATION": "1",
    # Off: with either on, every instrument is copied from flash to RAM
    "XM_TIMING_FUNCTIONS": "0",
    "XM_MUTING_FUNCTIONS": "0",
    "XM_PACKED_PATTERNS": "1",
    "XM_RAMPING": "0",  # xm_fastmix does its own ramping
    "XM_SAMPLE_RATE": "0",
    "XM_VERBOSE": "0",
    "XM_STRINGS": "0",
    "XM_LIBXM_DELTA_SAMPLES": "0",
    "XM_MICROSTEP_BITS": "12",
    "XM_PANNING_TYPE": "8",
    "XM_LOOPING_TYPE": "2",
    "XM_DISABLED_EFFECTS": "0ULL",
    "XM_DISABLED_VOLUME_EFFECTS": "0ULL",
    "XM_DISABLED_FEATURES": "0ULL",
}

global_env = DefaultEnvironment()


def defined(e):
    """The definitions of an environment, as a dict of name to value."""
    result = {}
    for d in e.get("CPPDEFINES", []):
        if isinstance(d, (list, tuple)):
            result[str(d[0])] = str(d[1]) if len(d) > 1 else "1"
        else:
            result[str(d)] = "1"
    return result


# Definitions in the project's build_flags reach this library too.
have = defined(global_env)
have.update(defined(env))
missing = [(k, v) for k, v in DEFAULTS.items() if k not in have]
env.Append(CPPDEFINES=missing)
if "NDEBUG" not in have:
    env.Append(CPPDEFINES=["NDEBUG"])  # libxm's assertions are for development
sample_type = have.get("XM_SAMPLE_TYPE", DEFAULTS["XM_SAMPLE_TYPE"])

# This file is fastmix/tools/pio_library.py, so the repository is two folders
# up. SCons does not set __file__; the code object has the script's path.
root = os.path.abspath(os.path.join(
    os.path.dirname(os.path.realpath((lambda: 0).__code__.co_filename)),
    "..", ".."))
generated = os.path.join(env.subst("$BUILD_DIR"), "craftmicro_libxm_generated")
os.makedirs(generated, exist_ok=True)
with open(os.path.join(root, "src", "xm.h.in")) as f:
    text = f.read().replace("@XM_SAMPLE_TYPE@", sample_type)
target = os.path.join(generated, "xm.h")
if not os.path.exists(target) or open(target).read() != text:
    with open(target, "w") as f:
        f.write(text)

# xm.h is needed by the project's own files too. The other two folders are
# only for this library: libxm's internal header, and a stand-in for the C23
# header <stdbit.h>, which some microcontroller C libraries do not have.
global_env.Append(CPPPATH=[generated])
env.Append(CPPPATH=[generated, os.path.join(root, "src"),
                    os.path.join(root, "fastmix", "compat")])
