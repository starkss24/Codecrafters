#include <iostream>
#include <string>
#include <filesystem>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <iomanip>
#include <algorithm>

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

// Helper that creates parent dirs before opening the file.
// `append` controls whether we truncate (>, 2>) or append (>>, 1>>, 2>>).
int openRedirectFile(const std::string& path, bool append) {
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }

    int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
    return open(path.c_str(), flags, 0644);
}

// --- Background job tracking -------------------------------------------

struct Job {
    int jobNumber;
    pid_t pid;
    std::string command; // command WITHOUT trailing "&" (added at display time for Running)
    std::string status;  // "Running" or "Done"
};

std::vector<Job> jobList;
int nextJobNumber = 1;

// Print the jobs list in bash-like format:
// [1]+  Running                 sleep 10 &
// [2]-  Running                 sleep 20 &
// [3]   Running                 sleep 30 &
// [1]+  Done                    cat /path/to/fifo
//
// Jobs are displayed in order by job number. The most recently
// started job (highest job number among tracked jobs) gets '+',
// the second most recent gets '-', and all others get a space.
//
// Before displaying, each job is checked (non-blocking) to see if
// its process has exited. Jobs found to have exited normally are
// shown with status "Done" (no trailing "&") and then removed from
// the job table so they don't appear again on the next call.
void printJobs() {
    // First, reap: check each job for normal exit via WNOHANG.
    for (Job& job : jobList) {
        if (job.status == "Running") {
            int status = 0;
            pid_t result = waitpid(job.pid, &status, WNOHANG);

            if (result == job.pid && WIFEXITED(status)) {
                job.status = "Done";
            }
        }
    }

    // jobList is appended to in launch order, and job numbers only
    // increase, so the list is already sorted by job number.
    size_t n = jobList.size();

    for (size_t idx = 0; idx < n; idx++) {
        const Job& job = jobList[idx];

        char marker = ' ';
        if (idx == n - 1) {
            marker = '+'; // most recently started job
        } else if (idx == n - 2) {
            marker = '-'; // second most recently started job
        }

        std::ostringstream line;
        line << "[" << job.jobNumber << "]" << marker << "  ";

        // Pad status to 24 characters total.
        line << std::left << std::setw(24) << job.status;

        line << job.command;
        if (job.status == "Running") {
            line << " &";
        }
        // Done entries have no trailing "&".

        std::cout << line.str() << std::endl;
    }

    // Now remove any jobs marked Done, so they don't show up again.
    jobList.erase(
        std::remove_if(jobList.begin(), jobList.end(),
            [](const Job& j) { return j.status == "Done"; }),
        jobList.end());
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

        // Detect trailing `&` -> run in background.
        bool runInBackground = false;
        if (!args.empty() && args.back() == "&") {
            runInBackground = true;
            args.pop_back();
        }

        if (args.empty()) {
            continue;
        }

        // Build the display command string used for `jobs` output.
        // This reflects the args as parsed (post tokenization, pre
        // redirection stripping) joined with single spaces. The
        // trailing " &" is NOT stored here -- it's added at display
        // time only for jobs that are still Running; Done jobs are
        // shown without it (see printJobs()).
        std::string displayCommand;
        for (size_t i = 0; i < args.size(); i++) {
            if (i > 0) displayCommand += " ";
            displayCommand += args[i];
        }

        bool redirectStdout = false;
        bool redirectStderr = false;
        bool appendStdout = false;
        bool appendStderr = false;

        std::string outputFile;
        std::string errorFile;

        for (size_t i = 0; i < args.size();) {

            // >> or 1>>  (append stdout) -- checked before > / 1> since they share a prefix
            if ((args[i] == ">>" || args[i] == "1>>") &&
                i + 1 < args.size()) {

                redirectStdout = true;
                appendStdout = true;
                outputFile = args[i + 1];

                args.erase(args.begin() + i,
                        args.begin() + i + 2);

                continue;
            }

            // > or 1>  (truncate stdout)
            if ((args[i] == ">" || args[i] == "1>") &&
                i + 1 < args.size()) {

                redirectStdout = true;
                appendStdout = false;
                outputFile = args[i + 1];

                args.erase(args.begin() + i,
                        args.begin() + i + 2);

                continue;
            }

            // 2>> (append stderr)
            if (args[i] == "2>>" &&
                i + 1 < args.size()) {

                redirectStderr = true;
                appendStderr = true;
                errorFile = args[i + 1];

                args.erase(args.begin() + i,
                        args.begin() + i + 2);

                continue;
            }

            // 2> (truncate stderr)
            if (args[i] == "2>" &&
                i + 1 < args.size()) {

                redirectStderr = true;
                appendStderr = false;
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

            int savedStdout = -1, fdOut = -1;
            int savedStderr = -1, fdErr = -1;

            if (redirectStdout) {
                fdOut = openRedirectFile(outputFile, appendStdout);
                savedStdout = dup(STDOUT_FILENO);
                dup2(fdOut, STDOUT_FILENO);
            }
            if (redirectStderr) {
                fdErr = openRedirectFile(errorFile, appendStderr);
                savedStderr = dup(STDERR_FILENO);
                dup2(fdErr, STDERR_FILENO);
            }

            std::cout << std::filesystem::current_path().string()
                      << std::endl;

            if (redirectStdout) {
                std::cout.flush();
                dup2(savedStdout, STDOUT_FILENO);
                close(savedStdout);
                close(fdOut);
            }
            if (redirectStderr) {
                std::cerr.flush();
                dup2(savedStderr, STDERR_FILENO);
                close(savedStderr);
                close(fdErr);
            }
        }
        else if (command == "cd") {
            if (args.size() < 2) {
                continue;
            }

            std::string path = args[1];

            int savedStderr = -1, fdErr = -1;
            if (redirectStderr) {
                fdErr = openRedirectFile(errorFile, appendStderr);
                savedStderr = dup(STDERR_FILENO);
                dup2(fdErr, STDERR_FILENO);
            }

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

            if (redirectStderr) {
                std::cerr.flush();
                dup2(savedStderr, STDERR_FILENO);
                close(savedStderr);
                close(fdErr);
            }
        }
        else if (command == "echo") {

            int savedStdout = -1, fdOut = -1;
            int savedStderr = -1, fdErr = -1;

            if (redirectStdout) {
                fdOut = openRedirectFile(outputFile, appendStdout);
                savedStdout = dup(STDOUT_FILENO);
                dup2(fdOut, STDOUT_FILENO);
            }
            if (redirectStderr) {
                fdErr = openRedirectFile(errorFile, appendStderr);
                savedStderr = dup(STDERR_FILENO);
                dup2(fdErr, STDERR_FILENO);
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
                close(fdOut);
            }
            if (redirectStderr) {
                std::cerr.flush();
                dup2(savedStderr, STDERR_FILENO);
                close(savedStderr);
                close(fdErr);
            }
        }
        else if (command == "jobs") {
            // List tracked background jobs that are still running.
            printJobs();
        }
        else if (command == "type") {

            int savedStdout = -1, fdOut = -1;
            int savedStderr = -1, fdErr = -1;

            if (redirectStdout) {
                fdOut = openRedirectFile(outputFile, appendStdout);
                savedStdout = dup(STDOUT_FILENO);
                dup2(fdOut, STDOUT_FILENO);
            }
            if (redirectStderr) {
                fdErr = openRedirectFile(errorFile, appendStderr);
                savedStderr = dup(STDERR_FILENO);
                dup2(fdErr, STDERR_FILENO);
            }

            if (args.size() >= 2) {
                std::string target = args[1];

                if (target == "echo" ||
                    target == "exit" ||
                    target == "type" ||
                    target == "pwd" ||
                    target == "cd" ||
                    target == "jobs") {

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
                close(fdOut);
            }
            if (redirectStderr) {
                std::cerr.flush();
                dup2(savedStderr, STDERR_FILENO);
                close(savedStderr);
                close(fdErr);
            }
        }
        else {
            std::string executable = findExecutable(command);

            if (executable.empty()) {
                std::cerr << command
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
                // child process: by default it inherits the shell's
                // stdout/stderr (and stdin) via fork(), so foreground
                // AND background jobs alike print straight to the
                // terminal unless an explicit redirection (>, >>, 2>,
                // 2>>) was given on the command line. We only touch
                // fds 1/2 here when the user asked for a redirect.
                if (redirectStdout) {
                    int fd = openRedirectFile(outputFile, appendStdout);
                    dup2(fd, STDOUT_FILENO);
                    close(fd);
                }

                if (redirectStderr) {
                    int fd = openRedirectFile(errorFile, appendStderr);
                    dup2(fd, STDERR_FILENO);
                    close(fd);
                }

                execv(executable.c_str(), cargs.data());
                std::exit(1);
            }
            else {
                if (runInBackground) {
                    // Background job: print [N] PID and return to the
                    // prompt immediately. Do NOT waitpid here.
                    std::cout << "[" << nextJobNumber << "] "
                              << pid << std::endl;

                    Job job;
                    job.jobNumber = nextJobNumber;
                    job.pid = pid;
                    job.command = displayCommand;
                    job.status = "Running";
                    jobList.push_back(job);

                    nextJobNumber++;
                }
                else {
                    waitpid(pid, nullptr, 0);
                }
            }
        }
    }

    return 0;
}