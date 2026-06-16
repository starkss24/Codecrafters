#include <iostream>
#include <string>
#include <filesystem>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>

std::string findExecutable(const std::string& command) {
    const char* pathEnv = std::getenv("PATH");

    if (!pathEnv) {
        return "";
    }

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
                return fullPath.string();
            }
        }
    }

    return "";
}

int main() {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    while (true) {
        std::cout << "$ ";

        std::string input;
        std::getline(std::cin, input);

        std::stringstream parser(input);

        std::string command;
        parser >> command;

        if (command == "exit") {
            break;
        }
        else if (command == "pwd") {
            std::cout << std::filesystem::current_path().string()
                      << std::endl;
        }
        else if (command == "cd") {
            std::string path;
            parser >> path;

            // Handle cd ~
            if (path == "~") {
                const char* home = std::getenv("HOME");

                if (home != nullptr) {
                    std::filesystem::current_path(home);
                }
            }
            else {
                std::filesystem::path target =
                    std::filesystem::absolute(path);

                if (std::filesystem::exists(target) &&
                    std::filesystem::is_directory(target)) {

                    std::filesystem::current_path(target);
                }
                else {
                    std::cout << "cd: "
                              << path
                              << ": No such file or directory"
                              << std::endl;
                }
            }
        }
        else if (command == "echo") {
            std::string output;
            std::getline(parser, output);

            if (!output.empty() && output[0] == ' ') {
                output.erase(0, 1);
            }

            std::cout << output << std::endl;
        }
        else if (command == "type") {
            std::string target;
            parser >> target;

            if (target == "echo" ||
                target == "exit" ||
                target == "type" ||
                target == "pwd" ||
                target == "cd") {

                std::cout << target
                          << " is a shell builtin"
                          << std::endl;
            }
            else {
                std::string executable = findExecutable(target);

                if (!executable.empty()) {
                    std::cout << target
                              << " is "
                              << executable
                              << std::endl;
                }
                else {
                    std::cout << target
                              << ": not found"
                              << std::endl;
                }
            }
        }
        else {
            std::string executable = findExecutable(command);

            if (executable.empty()) {
                std::cout << command
                          << ": command not found"
                          << std::endl;
                continue;
            }

            std::vector<std::string> args;
            args.push_back(command);

            std::string arg;
            while (parser >> arg) {
                args.push_back(arg);
            }

            std::vector<char*> cargs;
            for (auto& s : args) {
                cargs.push_back(const_cast<char*>(s.c_str()));
            }
            cargs.push_back(nullptr);

            pid_t pid = fork();

            if (pid == 0) {
                execv(executable.c_str(), cargs.data());
                std::exit(1);
            } else {
                waitpid(pid, nullptr, 0);
            }
        }
    }

    return 0;
}