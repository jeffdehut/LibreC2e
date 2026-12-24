#include "Recording.h"
#include <fmt/core.h>
#include <exception>
#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    bool compact = true;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            fmt::print("Usage: c1recording-convert [--full-detail] INPUT.c1rec [OUTPUT.c1rec]\n"
                       "Writes a new compact recording; preserves every life event and the original file.\n"
                       "--full-detail keeps all existing pictures, biology samples and checkpoints.\n");
            return 0;
        }
        if (arg == "--full-detail") compact = false;
        else paths.push_back(arg);
    }
    if (paths.empty() || paths.size() > 2) {
        fmt::print(stderr, "Expected an input recording and optional output filename; use --help.\n");
        return 2;
    }
    try {
        const std::filesystem::path input = paths[0];
        const auto output = paths.size() == 2 ? std::filesystem::path(paths[1]) :
            input.parent_path() / (input.stem().string() + (compact ? ".compact.c1rec" : ".converted.c1rec"));
        fmt::print("Converting {}\nNew copy: {}\n", input.string(), output.string());
        unsigned previous = 101;
        const auto result = Recording::convert_copy(input, output, compact, [&](uint64_t done, uint64_t total) {
            const auto percent = static_cast<unsigned>(100.0 * static_cast<double>(done) / static_cast<double>(total));
            if (percent / 5 != previous / 5) { fmt::print("{}%\n", percent); std::fflush(stdout); previous = percent; }
        });
        fmt::print("Verified: {} life events, {} pictures, {} biology samples, {} checkpoints.\n"
                   "{} -> {} bytes. Original preserved.\n", result.events, result.pictures,
                   result.samples, result.checkpoints, result.input_bytes, result.output_bytes);
        if (result.output_bytes < result.input_bytes)
            fmt::print("{:.1f}% smaller.\n", 100.0 * (1.0 - static_cast<double>(result.output_bytes) / static_cast<double>(result.input_bytes)));
        else
            fmt::print("No space reduction for this recording (it may already be compact); the converted copy was kept.\n");
        return 0;
    } catch (const std::exception& e) {
        fmt::print(stderr, "Conversion failed: {}\nOriginal preserved; no completed output was published.\n", e.what());
        return 1;
    }
}
