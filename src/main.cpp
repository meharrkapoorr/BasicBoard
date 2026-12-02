#include "app.h"
#include "platform.h"
#include <iostream>
#include <stdexcept>
#include <string_view>

int main(int argc, char** argv) {
    using namespace board;
    try {
        if (argc > 1) {
            const std::string_view flag(argv[1]);
            if (flag == "--version" && argc == 2) {
                std::cout << "Basic Board " BASICBOARD_VERSION "\n";
            } else if (flag == "--help" && argc == 2) {
                std::cout << "basicboard [--version | --config-path | --set-secret NAME | --delete-secret NAME]\n"
                          << "In the dashboard, press : for commands or F1 for help.\n";
            } else if (flag == "--config-path" && argc == 2) {
                std::cout << app_paths().config.string() << '\n';
            } else if ((flag == "--set-secret" || flag == "--delete-secret") && argc == 3) {
                const std::string_view name(argv[2]);
                if (name != "brave" && name != "google-key" && name != "google-client-secret")
                    throw std::runtime_error("secret names: brave, google-key, google-client-secret");
                if (flag == "--set-secret") secret_write(name, read_secret_line());
                else secret_delete(name);
                std::cout << "Credential store updated.\n";
            } else {
                throw std::runtime_error("unknown option. See basicboard --help");
            }
            return 0;
        }
        if (!terminal_session()) throw std::runtime_error("run Basic Board in an interactive terminal");
        auto paths = app_paths();
        auto config = load_config(paths.config);
        Board(std::move(paths), std::move(config)).run();
    } catch (const std::exception& e) {
        std::cerr << "basicboard: " << display_text(e.what()) << '\n';
        return 1;
    }
}
