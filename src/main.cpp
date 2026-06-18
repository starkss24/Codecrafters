#include <iostream>
#include <string>
#include <filesystem>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>

std::vector<std::string> parseCommand(const std::string& input) {
    std::vector<std::string> tokens;
    std::string current;

    bool inSingleQuote = false;
    bool inDoubleQuote = false;

    for (size_t i = 0; i < input.size(); i++) {
        char c = input[i];

        if (inSingleQuote) {
            if (c == '\'') {
                inSingleQuote = false;
            } else {
                current += c;
            }
            continue;
        }

        if (inDoubleQuote) {
            if (c == '"') {
                inDoubleQuote = false;
                continue;
            }

            if (c == '\\' && i + 1 < input.size()) {
                char next = input[i + 1];

                if (next == '"' || next == '\\') {
                    current += next;
                    i++;
                    continue;
                }

                current += '\\';
                continue;
            }

            current += c;
            continue;
        }

        if (c == '\\') {
            if (i + 1 < input.size()) {
                current += input[i + 1];
                i++;
            }
            continue;
        }

        if (c == '\'') {
            inSingleQuote = true;
            continue;
        }

        if (c == '"') {
            inDoubleQuote = true;
            continue;
        }

        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
            continue;
        }

        current += c;
    }

    if (!current.empty()) {
        tokens.push_back(current);
    }

    return tokens;
}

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

        std::vector<std::string> args = parseCommand(input);

        if (args.empty()) {
            continue;
        }

            bool redirectStdout = false;
            bool redirectStderr = false;

            std::string outputFile;
            std::string errorFile;

                for (size_t i = 0; i < args.size();) {

            if ((args[i] == ">" || args[i] == "1>") &&
                i + 1 < args.size()) {

                redirectStdout = true;
                outputFile = args[i + 1];

                args.erase(args.begin() + i,
                        args.begin() + i + 2);

                continue;
            }

            if (args[i] == "2>" &&
                i + 1 < args.size()) {

                redirectStderr = true;
                errorFile = args[i + 1];

                args.erase(args.begin() + i,
                        args.begin() + i + 2);

                continue;
            }

            ++i;
        }

        if (args.empty()) {
            continue;
        }

        std::string command = args[0];

        if (command == "exit") {
            break;
        }
        else if (command == "pwd") {

            int savedStdout = -1;
            int fd = -1;

            if (redirectStdout) {
                fd = open(outputFile.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC,
                          0644);

                savedStdout = dup(STDOUT_FILENO);
                dup2(fd, STDOUT_FILENO);
            }

            std::cout << std::filesystem::current_path().string()
                      << std::endl;

            if (redirectStdout) {
                std::cout.flush();
                dup2(savedStdout, STDOUT_FILENO);
                close(savedStdout);
                close(fd);
            }
        }
        else if (command == "cd") {
            if (args.size() < 2) {
                continue;
            }

            std::string path = args[1];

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
                    std::cerr << "cd: "
                              << path
                              << ": No such file or directory"
                              << std::endl;
                }
            }
        }
        else if (command == "echo") {

            int savedStdout = -1;
            int fd = -1;

            if (redirectStdout) {
                fd = open(outputFile.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC,
                          0644);

                savedStdout = dup(STDOUT_FILENO);
                dup2(fd, STDOUT_FILENO);
            }

            for (size_t i = 1; i < args.size(); i++) {
                if (i > 1) {
                    std::cout << " ";
                }
                std::cout << args[i];
            }

            std::cout << std::endl;

            if (redirectStdout) {
                std::cout.flush();
                dup2(savedStdout, STDOUT_FILENO);
                close(savedStdout);
                close(fd);
            }
        }
        else if (command == "type") {

            int savedStdout = -1;
            int fd = -1;

            if (redirectStdout) {
                fd = open(outputFile.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC,
                          0644);

                savedStdout = dup(STDOUT_FILENO);
                dup2(fd, STDOUT_FILENO);
            }

            if (args.size() >= 2) {
                std::string target = args[1];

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

            if (redirectStdout) {
                std::cout.flush();
                dup2(savedStdout, STDOUT_FILENO);
                close(savedStdout);
                close(fd);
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

            std::vector<char*> cargs;

            for (auto& arg : args) {
                cargs.push_back(const_cast<char*>(arg.c_str()));
            }

            cargs.push_back(nullptr);

            pid_t pid = fork();

                    if (pid == 0) {

            if (redirectStdout) {
                int fd = open(outputFile.c_str(),
                            O_WRONLY | O_CREAT | O_TRUNC,
                            0644);

                dup2(fd, STDOUT_FILENO);
                close(fd);
            }

            if (redirectStderr) {
                int fd = open(errorFile.c_str(),
                            O_WRONLY | O_CREAT | O_TRUNC,
                            0644);

                dup2(fd, STDERR_FILENO);
                close(fd);
            }

    execv(executable.c_str(), cargs.data());
    std::exit(1);
}
            else {
                waitpid(pid, nullptr, 0);
            }
        }
    }

    return 0;
}