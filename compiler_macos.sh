#!/bin/bash
# Holyverb - compilation locale macOS (Xcode + CMake + Git requis), binaire universel
cd "$(dirname "$0")"
cmake -B build -G Xcode -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" && cmake --build build --config Release || exit 1
echo "OK : build/Holyverb_artefacts/Release/VST3/Holyverb.vst3 -> ~/Library/Audio/Plug-Ins/VST3/"
