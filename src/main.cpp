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

// Compute the job number to assign to a newly launched background
// job. Job numbers are recycled, not just incremented forever:
//   - If the job table is empty, the next number is 1.
//   - Otherwise, it's one more than the highest job number currently
//     in the table (regardless of gaps left by jobs that have since
//     been reaped).
// This must be called AFTER any reaping that happened for this
// prompt cycle has already removed finished jobs, so that finished
// jobs' numbers are correctly freed up for reuse.
static int nextJobNumber() {
    if (jobList.empty()) {
        return 1;
    }

    int maxNumber = 0;
    for (const Job& job : jobList) {
        if (job.jobNumber > maxNumber) {
            maxNumber = job.jobNumber;
        }
    }

    return maxNumber + 1;
}

// Format and print a single job line, bash-style:
// [1]+  Running                 sleep 10 &
// [1]+  Done                    cat /path/to/fifo
//
// `marker` is '+', '-', or ' '.
static void printJobLine(const Job& job, char marker) {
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

// Non-blocking check (WNOHANG) of every Running job to see if it has
// exited. Any job found to have exited is marked "Done" in place
// (NOT printed, NOT removed yet -- callers decide how/whether to
// display and remove). Jobs already "Done" from a previous check are
// left alone.
static void checkExitedJobs() {
    for (Job& job : jobList) {
        if (job.status == "Running") {
            int status = 0;
            pid_t result = waitpid(job.pid, &status, WNOHANG);

            if (result == job.pid && WIFEXITED(status)) {
                job.status = "Done";
            }
        }
    }
}

// Remove every job currently marked "Done" from the table.
static void removeDoneJobs() {
    jobList.erase(
        std::remove_if(jobList.begin(), jobList.end(),
            [](const Job& j) { return j.status == "Done"; }),
        jobList.end());
}

// Automatic pre-prompt reaping: check for newly-exited jobs and print
// a "Done" line for each one (and ONLY those -- Running jobs are not
// printed here). Markers ('+'/'-') are computed from each job's
// position in the FULL job table (the table as it stood right before
// any removal), using the same "most recently started" / "second
// most recently started" rule used everywhere else. After printing,
// the newly-Done jobs are removed from the table so they don't
// appear again.
static void reapJobs() {
    checkExitedJobs();

    size_t n = jobList.size();

    for (size_t idx = 0; idx < n; idx++) {
        const Job& job = jobList[idx];

        if (job.status != "Done") {
            continue;
        }

        char marker = ' ';
        if (idx == n - 1) {
            marker = '+';
        } else if (idx == n - 2) {
            marker = '-';
        }

        printJobLine(job, marker);
    }

    removeDoneJobs();
}

// Print the jobs list in bash-like format: a SINGLE pass over the
// full job table, in job-number order, where each job -- whether it
// just transitioned to Done or is still Running -- is printed in its
// natural table position. Markers are computed from each job's index
// in the full (pre-removal) table, so a job that's still Running
// keeps the marker it would have had even if a later/earlier job in
// the table just got reaped. After printing, any jobs found Done
// (just now, or already) are removed from the table.
void printJobs() {
    checkExitedJobs();

    size_t n = jobList.size();

    for (size_t idx = 0; idx < n; idx++) {
        const Job& job = jobList[idx];

        char marker = ' ';
        if (idx == n - 1) {
            marker = '+';
        } else if (idx == n - 2) {
            marker = '-';
        }

        printJobLine(job, marker);
    }

    removeDoneJobs();
}

int main() {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    while (true) {
        // Automatic reaping before each prompt: check for completed
        // background jobs, print their Done line, and remove them
        // from the table. This runs after any command (foreground,
        // builtin, background launch, or empty input) and before the
        // "$ " prompt is shown.
        reapJobs();

        std::cout << "$ ";

        std::string input;
        if (!std::getline(std::cin, input)) {
            break;
        }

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
        // shown without it (see printJobLine()).
        std::string displayCommand;
        for (size_t i = 0; i < args.size(); i++) {
            if (i > 0) displayCommand += " ";
            displayCommand += args[i];
        }

        // Split on bare "|" tokens into pipeline segments. Each
        // segment is itself a token vector (command + its own
        // arguments/redirections), exactly like `args` was before.
        // A line with no "|" produces a single segment equal to the
        // whole of `args` (the normal, non-pipeline case).
        std::vector<std::vector<std::string>> pipelineSegments;
        {
            std::vector<std::string> currentSegment;
            for (const std::string& tok : args) {
                if (tok == "|") {
                    pipelineSegments.push_back(currentSegment);
                    currentSegment.clear();
                } else {
                    currentSegment.push_back(tok);
                }
            }
            pipelineSegments.push_back(currentSegment);
        }

        bool isPipeline = pipelineSegments.size() > 1;

        // Builtin names recognized both for plain commands and as
        // pipeline segments. Kept as a small helper so the pipeline
        // path and the rest of main() agree on what counts as a
        // builtin.
        auto isBuiltinName = [](const std::string& name) {
            return name == "echo" || name == "exit" || name == "type" ||
                   name == "pwd" || name == "cd" || name == "jobs";
        };

        if (isPipeline) {
            // Each segment is either a shell builtin (echo, type,
            // pwd, cd, jobs, exit) or must resolve to an external
            // executable. Builtins run in their own forked child too
            // (so the pipe plumbing is identical for every segment),
            // but instead of execv() they run the builtin's logic
            // directly against whatever stdin/stdout the pipe wiring
            // set up, then exit the child. This means a pipeline
            // builtin never mutates the real shell's state (cwd, job
            // table, etc.) -- exactly like bash, where each pipeline
            // stage is its own subshell.
            size_t numCommands = pipelineSegments.size();

            std::vector<std::string> executables(numCommands);
            std::vector<bool> isBuiltin(numCommands, false);
            bool allFound = true;

            for (size_t i = 0; i < numCommands; i++) {
                if (pipelineSegments[i].empty()) {
                    allFound = false;
                    continue;
                }

                const std::string& segCommand = pipelineSegments[i][0];

                if (isBuiltinName(segCommand)) {
                    isBuiltin[i] = true;
                    continue;
                }

                std::string exe = findExecutable(segCommand);
                if (exe.empty()) {
                    std::cerr << segCommand
                              << ": command not found"
                              << std::endl;
                    allFound = false;
                } else {
                    executables[i] = exe;
                }
            }

            if (!allFound) {
                continue;
            }

            // Create numCommands-1 pipes connecting consecutive
            // commands' stdout -> next command's stdin.
            std::vector<int> pipeFds(2 * (numCommands - 1));
            for (size_t i = 0; i + 1 < numCommands; i++) {
                if (pipe(&pipeFds[2 * i]) == -1) {
                    std::cerr << "pipe creation failed" << std::endl;
                    allFound = false;
                    break;
                }
            }

            if (!allFound) {
                continue;
            }

            std::vector<pid_t> pids(numCommands);

            for (size_t i = 0; i < numCommands; i++) {
                pid_t pid = fork();

                if (pid == 0) {
                    // Child: hook up stdin from the previous pipe (if
                    // any) and stdout to the next pipe (if any), then
                    // close ALL pipe fds (both ends, every pipe) in
                    // the child before running the command, since
                    // dup2'd copies are what's actually used.
                    if (i > 0) {
                        dup2(pipeFds[2 * (i - 1)], STDIN_FILENO);
                    }
                    if (i + 1 < numCommands) {
                        dup2(pipeFds[2 * i + 1], STDOUT_FILENO);
                    }

                    for (size_t k = 0; k < pipeFds.size(); k++) {
                        close(pipeFds[k]);
                    }

                    if (isBuiltin[i]) {
                        // Run the builtin's logic directly in this
                        // forked child, writing to/reading from
                        // whatever stdin/stdout the pipe wiring just
                        // set up above. The child exits afterward;
                        // none of this touches the real shell's
                        // state (cwd, job table) since it's a
                        // separate process.
                        const std::vector<std::string>& segArgs = pipelineSegments[i];
                        const std::string& segCommand = segArgs[0];

                        if (segCommand == "echo") {
                            for (size_t a = 1; a < segArgs.size(); a++) {
                                if (a > 1) {
                                    std::cout << " ";
                                }
                                std::cout << segArgs[a];
                            }
                            std::cout << std::endl;
                        }
                        else if (segCommand == "pwd") {
                            std::cout << std::filesystem::current_path().string()
                                      << std::endl;
                        }
                        else if (segCommand == "cd") {
                            if (segArgs.size() >= 2) {
                                std::string path = segArgs[1];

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
                        }
                        else if (segCommand == "jobs") {
                            printJobs();
                        }
                        else if (segCommand == "type") {
                            if (segArgs.size() >= 2) {
                                std::string target = segArgs[1];

                                if (isBuiltinName(target)) {
                                    std::cout << target
                                              << " is a shell builtin"
                                              << std::endl;
                                }
                                else {
                                    std::string targetExe = findExecutable(target);

                                    if (!targetExe.empty()) {
                                        std::cout << target
                                                  << " is "
                                                  << targetExe
                                                  << std::endl;
                                    }
                                    else {
                                        std::cout << target
                                                  << ": not found"
                                                  << std::endl;
                                    }
                                }
                            }
                        }
                        else if (segCommand == "exit") {
                            // `exit` as a pipeline segment just ends
                            // this child (it cannot terminate the
                            // real shell process from here).
                        }

                        std::cout.flush();
                        std::exit(0);
                    }

                    std::vector<char*> cargs;
                    for (auto& arg : pipelineSegments[i]) {
                        cargs.push_back(const_cast<char*>(arg.c_str()));
                    }
                    cargs.push_back(nullptr);

                    execv(executables[i].c_str(), cargs.data());
                    std::exit(1);
                }
                else if (pid > 0) {
                    pids[i] = pid;
                }
                else {
                    std::cerr << "fork failed" << std::endl;
                }
            }

            // Parent: close all pipe fds (it doesn't read/write any
            // of them -- the children do), then wait for every child
            // in the pipeline to finish.
            for (size_t k = 0; k < pipeFds.size(); k++) {
                close(pipeFds[k]);
            }

            for (size_t i = 0; i < numCommands; i++) {
                waitpid(pids[i], nullptr, 0);
            }

            continue;
        }

        // Single-command path (no "|" in the input). pipelineSegments
        // has exactly one element here, equal to args before any
        // redirection tokens were stripped -- the rest of this loop
        // continues to operate on `args` exactly as before.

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
            // (Reaps first internally via reapJobs(), same logic as
            // the automatic pre-prompt reaping.)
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
                    int jobNumber = nextJobNumber();

                    std::cout << "[" << jobNumber << "] "
                              << pid << std::endl;

                    Job job;
                    job.jobNumber = jobNumber;
                    job.pid = pid;
                    job.command = displayCommand;
                    job.status = "Running";
                    jobList.push_back(job);
                }
                else {
                    waitpid(pid, nullptr, 0);
                }
            }
        }
    }

    return 0;
}