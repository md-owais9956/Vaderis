// Vaderis server entry point: resolve configuration, then run the Application.

#include <exception>
#include <iostream>

#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/shutdown_signal.hpp"
#include "server/application.hpp"

int main(int argc, char** argv) {
    using namespace vaderis;

    ServerConfig config;
    try {
        const CommandLine commandLine = parseCommandLine(argc, argv);
        if (commandLine.showHelp) {
            std::cout << usageText(argc > 0 ? argv[0] : "vaderis-server");
            return 0;
        }
        if (commandLine.showVersion) {
            std::cout << "vaderis-server " << VADERIS_VERSION << '\n';
            return 0;
        }
        config = buildConfig(commandLine, processEnvironment);
    } catch (const ConfigError& error) {
        std::cerr << "configuration error: " << error.what() << "\nRun with --help for usage.\n";
        return 64;  // EX_USAGE
    }

    Logger logger(config.logLevel);
    ShutdownSignal::installHandlers();

    try {
        server::Application application(config, logger);
        return application.run();
    } catch (const std::exception& error) {
        logger.error(std::string("fatal error: ") + error.what());
        return 1;
    }
}
