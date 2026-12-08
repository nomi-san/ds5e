// ds5e command-line tool. MIT License.
#include <ds5e/sdk.hpp>

#include <cstdio>
#include <cstring>

namespace {

void usage()
{
    std::puts(
        "usage: ds5e <command> [options]\n"
        "\n"
        "commands (planned, not implemented yet):\n"
        "  discover     list boards on the local network\n"
        "  setup        write address, port, key and label to a board over USB\n"
        "  monitor      show a board's status and feedback\n"
        "  pattern      send test input to a board\n"
        "  agent        drive a board from a gamepad or the keyboard\n"
        "  bootloader   reboot a board in setup mode into its bootloader\n"
        "\n"
        "  --version    print the tool and protocol versions");
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--version") == 0) {
        const ds5e::Version v = ds5e::sdk_version();
        std::printf("ds5e %d.%d.%d, protocol v%u\n", v.major, v.minor, v.patch,
                    ds5e::protocol_version);
        return 0;
    }
    usage();
    return argc > 1 ? 2 : 0;
}
