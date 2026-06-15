#include <iostream>
#include <string>
#include <filesystem>
#include <cstdlib>
#include <sstream>

int main() {
  std::cout << std::unitbuf;
  std::cerr << std::unitbuf;

  while (true) {
    std::cout << "$ ";

    std::string input;
    std::getline(std::cin, input);

    if (input == "exit") {
      break;
    }
    else if (input.substr(0, 5) == "echo ") {
      std::cout << input.substr(5) << std::endl;
    }
    else if (input.substr(0, 5) == "type ") {
      std::string command = input.substr(5);

      // Check builtins first
      if (command == "echo" ||
          command == "exit" ||
          command == "type") {
        std::cout << command << " is a shell builtin" << std::endl;
      }
      else {
        bool found = false;

        const char* pathEnv = std::getenv("PATH");

        if (pathEnv != nullptr) {
          std::stringstream ss(pathEnv);
          std::string dir;

          while (std::getline(ss, dir, ':')) {
            std::filesystem::path fullPath =
                std::filesystem::path(dir) / command;

            if (std::filesystem::exists(fullPath)) {
              auto perms = std::filesystem::status(fullPath).permissions();

              if ((perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none ||
                  (perms & std::filesystem::perms::group_exec) != std::filesystem::perms::none ||
                  (perms & std::filesystem::perms::others_exec) != std::filesystem::perms::none) {

                std::cout << command << " is "
                          << fullPath.string()
                          << std::endl;

                found = true;
                break;
              }
            }
          }
        }

        if (!found) {
          std::cout << command << ": not found" << std::endl;
        }
      }
    }
    else {
      std::cout << input << ": command not found" << std::endl;
    }
  }
}