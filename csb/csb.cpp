#include "csb.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
  constexpr std::string_view stockfish_version{"sf_19"};
  constexpr std::string_view stockfish_network{"nn-1a298aa575a0.nnue"};
  constexpr std::string_view chess_library_commit{"19b1ba5988df79135383892bd9c5131a7d2ce7b8"};

  void write_integer(std::ofstream &stream, const std::uint64_t value, const int bytes)
  {
    for (int index{}; index < bytes; ++index) stream.put(static_cast<char>((value >> (8 * index)) & 0xFF));
  }

  // MSVC has no equivalent of .incbin, and the network is far too large for a source array, so on Windows this writes
  // a COFF object that defines the two (mangled) symbols which Stockfish's network.cpp expects to find.
  void write_network_object(const std::filesystem::path &network, const std::filesystem::path &object)
  {
    constexpr std::uint32_t header_size{20 + 40};
    constexpr std::uint32_t data_offset{64};
    const std::string data_symbol{"?gEmbeddedNNUEData@@3QBEB"};
    const std::string size_symbol{"?gEmbeddedNNUESize@@3IB"};
    const auto network_size{static_cast<std::uint32_t>(std::filesystem::file_size(network))};
    const auto section_size{data_offset + network_size};

    std::ofstream stream{object, std::ios::binary};
    write_integer(stream, 0x8664, 2);
    write_integer(stream, 1, 2);
    write_integer(stream, 0, 4);
    write_integer(stream, header_size + section_size, 4);
    write_integer(stream, 2, 4);
    write_integer(stream, 0, 2);
    write_integer(stream, 0, 2);

    stream.write(".rdata\0\0", 8);
    write_integer(stream, 0, 8);
    write_integer(stream, section_size, 4);
    write_integer(stream, header_size, 4);
    write_integer(stream, 0, 8);
    write_integer(stream, 0, 4);
    write_integer(stream, 0x40700040, 4); // Initialized data, 64 byte aligned, readable.

    write_integer(stream, network_size, 4);
    for (std::uint32_t index{4}; index < data_offset; ++index) stream.put('\0');
    std::ifstream input{network, std::ios::binary};
    stream << input.rdbuf();

    const auto write_symbol{[&stream](const std::uint32_t name_offset, const std::uint32_t value)
                            {
                              write_integer(stream, 0, 4);
                              write_integer(stream, name_offset, 4);
                              write_integer(stream, value, 4);
                              write_integer(stream, 1, 2);
                              write_integer(stream, 0, 2);
                              write_integer(stream, 2, 1);
                              write_integer(stream, 0, 1);
                            }};
    write_symbol(4, data_offset);
    write_symbol(static_cast<std::uint32_t>(4 + data_symbol.size() + 1), 0);
    write_integer(stream, 4 + data_symbol.size() + 1 + size_symbol.size() + 1, 4);
    stream << data_symbol << '\0' << size_symbol << '\0';
    if (!stream || !input) throw std::runtime_error("Failed to write network object.");
  }

  std::filesystem::path stockfish_output()
  { return csb::path("build/stockfish_output") / (csb::target_configuration == RELEASE ? "release" : "debug"); }

  // Stockfish is always optimised, and is compiled apart from the program because it does not build cleanly with our
  // warning level. The bridge is compiled with it so that Stockfish's headers always see the same flags.
  void build_stockfish()
  {
    if (csb::host_architecture != "x64") throw std::runtime_error("Stockfish is only configured for x64.");

    const auto source{csb::path("build/stockfish")};
    const auto network{csb::path("build/network") / stockfish_network};
    const auto output{stockfish_output()};
    csb::archive_install({std::format("https://github.com/official-stockfish/Stockfish/archive/refs/tags/{}.tar.gz",
                                      stockfish_version),
                          source,
                          {std::format("Stockfish-{}/src", stockfish_version),
                           std::format("Stockfish-{}/Copying.txt", stockfish_version)},
                          {}});
    csb::file_install(
      {std::format("https://tests.stockfishchess.org/api/nn/{}", stockfish_network), network, {}});
    csb::mkdir(output);

    const std::string object_extension{csb::host_platform == WINDOWS ? ".obj" : ".o"};
    const std::string definitions{
      csb::host_platform == WINDOWS
        ? "/DNDEBUG /DUNIVERSAL_BINARY /DUSE_AVX2 /DUSE_SSE41 /DUSE_SSSE3 /DUSE_SSE2 /DUSE_POPCNT"
        : "-DNDEBUG -DUNIVERSAL_BINARY -DUSE_AVX2 -DUSE_SSE41 -DUSE_SSSE3 -DUSE_SSE2 -DUSE_POPCNT -DIS_64BIT "
          "-DUSE_PTHREADS"};
    const std::string command{
      csb::host_platform == WINDOWS
        ? std::format("cl /nologo /std:c++20 /O2 /{} /EHsc /bigobj /Zc:preprocessor /w /arch:AVX2 {} /I{} "
                      "/Iprogram\\bridge /c (FIRST) /Fo[FIRST]",
                      csb::target_configuration == RELEASE ? "MT" : "MTd", definitions, source.string())
        : std::format("g++ -std=c++20 -O3 -w -mavx2 -mbmi -mpopcnt {} -I{} -Iprogram/bridge -c (FIRST) -o [FIRST]",
                      definitions, source.string())};

    const auto sources{csb::choose_files({source}, [](const auto &file)
                                         {
                                           return file.extension() == ".cpp" && file.filename() != "main.cpp" &&
                                                  file.parent_path().filename() != "universal";
                                         })};
    csb::multi_task_run(command, sources, {output / ("(filename.stem)" + object_extension)});
    const auto bridge{output / ("bridge" + object_extension)};
    csb::task_run(command, {csb::path("program/bridge/bridge.cpp"), csb::path("program/bridge/bridge.hpp")}, {bridge});

    const auto network_object{output / ("network_data" + object_extension)};
    if (!csb::exists(network_object))
    {
      if (csb::host_platform == WINDOWS)
        write_network_object(network, network_object);
      else
      {
        const auto assembly{output / "network_data.s"};
        csb::write_file<std::string>(
          assembly, std::format(".section .rodata\n.balign 64\n.global gEmbeddedNNUEData\ngEmbeddedNNUEData:\n"
                                ".incbin \"{}\"\nnetwork_end:\n.balign 4\n.global gEmbeddedNNUESize\n"
                                "gEmbeddedNNUESize:\n.long network_end - gEmbeddedNNUEData\n"
                                ".section .note.GNU-stack,\"\",%progbits\n",
                                network.string()));
        csb::task_run(std::format("gcc -c {} -o {}", assembly.string(), network_object.string()));
      }
    }

    std::vector<std::filesystem::path> objects{bridge, network_object};
    for (const auto &file : sources) objects.push_back(output / (file.stem().string() + object_extension));
    csb::task_run(csb::host_platform == WINDOWS ? "lib /NOLOGO /OUT:[FIRST] ()" : "ar rcs [FIRST] ()", objects,
                  {output / (csb::host_platform == WINDOWS ? "stockfish.lib" : "libstockfish.a")});
    csb::library_directories.push_back(output);
  }
}

void csb::configure()
{
  csb::target_name = "TerminalChess";
  csb::target_artifact = EXECUTABLE;
  csb::target_linkage = STATIC;
  csb::target_subsystem = CONSOLE;
  csb::target_configuration = RELEASE;
  csb::cxx_standard = CXX20;
  csb::warning_level = W4;
  csb::definitions = {"CURL_STATICLIB"};
  csb::include_files = csb::choose_files({"program/include"}, {}, {"program/bridge/bridge.hpp"});
  csb::source_files = csb::choose_files({"program/source"});
  const std::string debug_suffix{csb::target_configuration == RELEASE ? "" : "-d"};
  if (csb::host_platform == WINDOWS)
    csb::libraries = {"stockfish", "ftxui-component", "ftxui-dom", "ftxui-screen", "nayuki-qr-code-generator",
                      "libcurl" + debug_suffix, "zs",        "kernel32",        "user32",    "shell32",      "advapi32",
                      "ws2_32",    "crypt32",         "secur32",   "bcrypt",       "iphlpapi",
                      "winmm"};
  else if (csb::host_platform == LINUX)
    csb::libraries = {"stockfish", "ftxui-component", "ftxui-dom", "ftxui-screen", "nayuki-qr-code-generator",
                      "curl" + debug_suffix, "ssl",       "crypto",          "z",         "pthread",      "dl",
                      "m",         "c"};
}

int csb::clean()
{
  csb::clean_build();
  return csb::success;
}

int csb::build()
{
  csb::vcpkg_install("2026.07.29", {{"builtin-baseline", "9e593bb18ea69cc5095e012465dcd675a822ed0d"},
                                    {"dependencies",
                                     {
                                       "ftxui",
                                       "nlohmann-json",
                                       "nayuki-qr-code-generator",
                                       {
                                         {"name", "curl"},
                                         {"default-features", false},
                                         {"features", {"ssl"}},
                                       },
                                     }}});
  csb::file_install({std::format("https://raw.githubusercontent.com/Disservin/chess-library/{}/include/chess.hpp",
                                 chess_library_commit),
                     csb::path("build/chess_library/chess.hpp"),
                     {}});
  csb::external_include_directories.push_back(csb::path("build/chess_library"));
  build_stockfish();

  csb::generate_compile_commands();
  csb::generate_clangd({{"Diagnostics", {{"UnusedIncludes", "Strict"}, {"MissingIncludes", "Strict"}}}});

  csb::compile();
  csb::link();
  return csb::success;
}

int csb::run()
{
  // csb::run_target pipes the output of the program, but a terminal interface needs the real console.
  const auto directory{csb::path("build") / (csb::target_configuration == RELEASE ? "release" : "debug")};
  const auto executable{directory / (csb::host_platform == WINDOWS ? "TerminalChess.exe" : "TerminalChess")};
  if (!csb::exists(executable)) throw std::runtime_error("Build the project before running it.");
  return std::system(executable.string().c_str()) == 0 ? csb::success : csb::failure;
}

CSB_MAIN()
