#include <iostream>
#include <string>
#include <sstream>

int main() {
    // Flush after every std::cout / std::cerr
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    while (true) {
        std::cout << "$ ";

        std::string input;
        std::getline(std::cin, input);

        std::string command;
        std::string arg;

        std::stringstream ss(input);
        ss >> command >> arg;

        if (input == "exit 0") {
            break;
        }
        else if (command == "echo") {
            std::cout << input.substr(5) << std::endl;
        }
        else if (command == "type") {
            if (arg == "echo" || arg == "exit" || arg == "type") {
                std::cout << arg << " is a shell builtin" << std::endl;
            } else {
                std::cout << arg << ": not found" << std::endl;
            }
        }
        else {
            std::cout << input << ": command not found" << std::endl;
        }
    }

    return 0;
}