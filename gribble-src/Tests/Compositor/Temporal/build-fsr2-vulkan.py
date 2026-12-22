#!/usr/bin/env python3
"""Build the optional FSR 2.2.1 Vulkan archive from AMD's SDK sources."""

import argparse
import itertools
from pathlib import Path
import re
import struct
import subprocess
import tempfile

PIN = "1680d1edd5c034f88ebbbb793d8b88f8842cf804"
PASSES = (
    "depth_clip",
    "reconstruct_previous_depth",
    "lock",
    "accumulate",
    "accumulate",
    "rcas",
    "compute_luminance_pyramid",
    "autogen_reactive",
    "tcr_autogen",
)

# Native archive uses full precision shaders and render-resolution, unjittered
# motion. Those choices match the adapter and avoid an optional device feature.
PORT_HEADER = """#include <locale>
#include <codecvt>
#include <cwchar>
#include <cstring>
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
template <std::size_t N>
void wcscpy_s(wchar_t (&destination)[N], wchar_t const* source)
{
    std::wcsncpy(destination, source, N - 1);
    destination[N - 1] = L'\\0';
}
"""


def run(*command, capture=False):
    return subprocess.run(command, check=True, text=True, capture_output=capture).stdout


def compile_shader(source, output, pass_index, lut, reversed_depth):
    shader_name = PASSES[pass_index]
    definitions = {
        "FFX_GLSL": 1,
        "FFX_GPU": 1,
        "FFX_HALF": 0,
        "FFX_FSR2_OPTION_UPSAMPLE_USE_LANCZOS_TYPE": 2,
        "FFX_FSR2_OPTION_REPROJECT_USE_LANCZOS_TYPE": lut,
        "FFX_FSR2_OPTION_HDR_COLOR_INPUT": 0,
        "FFX_FSR2_OPTION_LOW_RESOLUTION_MOTION_VECTORS": 1,
        "FFX_FSR2_OPTION_JITTERED_MOTION_VECTORS": 0,
        "FFX_FSR2_OPTION_INVERTED_DEPTH": reversed_depth,
        "FFX_FSR2_OPTION_APPLY_SHARPENING": int(pass_index == 4),
    }
    run(
        "glslangValidator", "-V", "--target-env", "vulkan1.1", "-S", "comp", "-Os",
        *(f"-D{name}={value}" for name, value in definitions.items()),
        str(source / "shaders" / f"ffx_fsr2_{shader_name}_pass.glsl"), "-o", str(output),
        capture=True,
    )
    run("spirv-val", "--target-env", "vulkan1.1", str(output))
    assembly = run("spirv-dis", str(output), capture=True)
    names = dict(re.findall(r'OpName (%\S+) "([^"]+)"', assembly))
    sets = dict(re.findall(r"OpDecorate (%\S+) DescriptorSet (\d+)", assembly))
    bindings = [(int(index), names[symbol]) for symbol, index in
                re.findall(r"OpDecorate (%\S+) Binding (\d+)", assembly) if sets[symbol] == "1"]
    arrays = [[], [], []]
    for index, name in sorted(bindings):
        if name.startswith("s_"):
            continue
        if name.startswith("rw_"):
            arrays[0].append((index, name))
        elif name.startswith("r_"):
            arrays[1].append((index, name))
        elif name.startswith("cb"):
            arrays[2].append((index, name))
        else:
            raise ValueError(f"Unrecognized SDK shader binding {name}")
    return output.read_bytes(), arrays


def shader_translation_unit(source, directory):
    result = ['#include "vk/shaders/ffx_fsr2_shaders_vk.h"']
    dispatch = ["    switch (static_cast<unsigned>(pass) * 4 + (options & 1) + ((options >> 3) & 2)) {"]
    for pass_index, lut, reverse in itertools.product(range(len(PASSES)), range(2), range(2)):
        key = pass_index * 4 + lut + reverse * 2
        label = f"pass_{key}"
        blob, arrays = compile_shader(source, directory / "shader.spv", pass_index, lut, reverse)
        words = struct.iter_unpack("<I", blob)
        result.append(f"static uint32_t const {label}[] = {{")
        line = []
        for word, in words:
            line.append(f"0x{word:08x}")
            if len(line) == 8:
                result.append("    " + ", ".join(line) + ",")
                line = []
        if line:
            result.append("    " + ", ".join(line) + ",")
        result.append("};")
        pointers = []
        for kind, entries in enumerate(arrays):
            if not entries:
                pointers.extend(("nullptr", "nullptr"))
                continue
            names = f"{label}_names_{kind}"
            indices = f"{label}_bindings_{kind}"
            result.append(f"static char const* {names}[] = {{ " + ", ".join(f'"{name}"' for _, name in entries) + " };")
            result.append(f"static uint32_t const {indices}[] = {{ " + ", ".join(str(i) for i, _ in entries) + " };")
            pointers.extend((names, indices))
        counts = ", ".join(str(len(a)) for a in arrays)
        dispatch.append(f"    case {key}: return {{ reinterpret_cast<uint8_t const*>({label}), sizeof({label}), {counts}, {', '.join(pointers)} }};")
    result += [
        "Fsr2ShaderBlobVK fsr2GetPermutationBlobByIndexVK(FfxFsr2Pass pass, uint32_t options)",
        "{",
        "    if ((options & (2 | 4 | 8)) != 4)",
        "        return {};",
        *dispatch,
        "    default: return {};",
        "    }",
        "}",
    ]
    translation_unit = directory / "shader-blobs.cpp"
    translation_unit.write_text("\n".join(result) + "\n")
    return translation_unit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path, help=f"AMD SDK checkout at {PIN}")
    parser.add_argument("archive", type=Path)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = args.sdk.resolve() / "src/ffx-fsr2-api"
    if run("git", "-C", str(args.sdk), "rev-parse", "HEAD", capture=True).strip() != PIN:
        raise SystemExit(f"Expected AMD SDK commit {PIN}")
    with tempfile.TemporaryDirectory(prefix="gribble-fsr2-") as temporary:
        directory = Path(temporary)
        header = directory / "port.h"
        header.write_text(PORT_HEADER)
        sources = [
            source / "ffx_assert.cpp",
            source / "ffx_fsr2.cpp",
            source / "vk/ffx_fsr2_vk.cpp",
            shader_translation_unit(source, directory),
        ]
        objects = []
        for file in sources:
            target = directory / (file.stem + ".o")
            run(args.cxx, "-std=c++20", "-DFFX_GCC", "-fPIC", "-O2", "-include", str(header),
                "-I", str(source), "-c", str(file), "-o", str(target))
            objects.append(str(target))
        args.archive.parent.mkdir(parents=True, exist_ok=True)
        run("ar", "rcs", str(args.archive), *objects)


if __name__ == "__main__":
    main()
