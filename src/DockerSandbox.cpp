#include "DockerSandbox.h"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include "AlgorithmUtils.h"

namespace {

using algorithm_utils::AbsolutePath;
using algorithm_utils::RunCommand;

std::string ImageFromEnv(const char* env_name, const std::string& default_image)
{
    const char* value = std::getenv(env_name);
    return (value != nullptr && *value != '\0') ? std::string(value) : default_image;
}

std::string CurrentUser()
{
    return std::to_string(static_cast<long long>(::getuid())) + ":" +
           std::to_string(static_cast<long long>(::getgid()));
}

std::string ShellQuote(const std::string& value)
{
    std::string quoted = "'";
    for (char ch : value) {
        if (ch == '\'') {
            quoted += "'\\''";
        } else {
            quoted.push_back(ch);
        }
    }
    quoted.push_back('\'');
    return quoted;
}

void AppendLog(const std::filesystem::path& log_path, const std::string& message)
{
    std::ofstream log(log_path, std::ios::out | std::ios::app);
    log << message << '\n';
}

std::vector<std::string> BaseDockerArgs(const std::string& tmpfs_size)
{
    return {
        "docker", "run", "--rm",
        "--network", "none",
        "--cap-drop", "ALL",
        "--security-opt", "no-new-privileges",
        "--user", CurrentUser(),
        "-e", "HOME=/tmp",
        "--read-only",
        "--tmpfs", "/tmp:rw,nosuid,nodev,size=" + tmpfs_size
    };
}

std::filesystem::path MakeRunSandboxDir()
{
    static std::atomic<unsigned long long> counter{0};
    const std::filesystem::path sandbox_dir =
        std::filesystem::temp_directory_path() /
        ("pureccl_run_" + std::to_string(::getpid()) + "_" +
         std::to_string(counter.fetch_add(1)));
    return sandbox_dir;
}

} // namespace

namespace docker_sandbox {

std::string CompileImage()
{
    return ImageFromEnv("PURECCL_COMPILE_IMAGE", "pureccl-compile:ubuntu24.04");
}

std::string RunImage()
{
    return ImageFromEnv("PURECCL_RUN_IMAGE", "pureccl-run:ubuntu24.04");
}

bool CompileSourceToBinary(
    const std::filesystem::path& source_file,
    const std::filesystem::path& build_dir,
    const std::filesystem::path& compile_common_dir,
    const std::string& class_name,
    const std::filesystem::path& log_path,
    const std::filesystem::path& binary_output)
{
    const std::filesystem::path build_source_dir = build_dir / "source";
    const std::filesystem::path obj_dir = build_dir / "obj";

    std::error_code ec;
    std::filesystem::remove_all(build_dir, ec);
    ec.clear();
    std::filesystem::create_directories(build_source_dir, ec);
    if (ec) {
        AppendLog(log_path, "failed to create build source directory: " + ec.message());
        return false;
    }
    std::filesystem::create_directories(obj_dir, ec);
    if (ec) {
        AppendLog(log_path, "failed to create build object directory: " + ec.message());
        return false;
    }
    {
        std::ofstream log(log_path, std::ios::out | std::ios::trunc);
    }

    const std::filesystem::path build_source_path =
        build_source_dir / std::filesystem::path(source_file).filename();
    std::filesystem::copy_file(source_file,
                               build_source_path,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        AppendLog(log_path, "failed to copy source into build area: " + ec.message());
        return false;
    }

    const std::string container_source =
        "/build/source/" + build_source_path.filename().string();
    const std::string script_path = "/build/compile_inside.sh";
    const std::filesystem::path host_script_path = build_dir / "compile_inside.sh";

    {
        std::ofstream script(host_script_path, std::ios::out | std::ios::trunc);
        if (!script.is_open()) {
            AppendLog(log_path, "failed to create compile script");
            return false;
        }
        script << "set -e\n"
               << "g++ -std=c++17 -I/compile_common -include "
               << ShellQuote(container_source)
               << " " << ShellQuote("-DPURECCL_ALGORITHM_CLASS=" + class_name)
               << " -c /compile_common/main.cpp -o /build/obj/main.o\n"
               << "g++ -std=c++17 -I/compile_common -c /compile_common/CCLBase.cpp"
               << " -o /build/obj/CCLBase.o\n"
               << "g++ -std=c++17 -I/compile_common -c /compile_common/CCLRunner.cpp"
               << " -o /build/obj/CCLRunner.o\n"
               << "g++ -std=c++17 -I/compile_common -c /compile_common/load_input.cpp"
               << " -o /build/obj/load_input.o\n"
               << "g++ /build/obj/main.o /build/obj/CCLBase.o"
               << " /build/obj/CCLRunner.o /build/obj/load_input.o"
               << " -o /build/runner\n";
    }

    const std::filesystem::path abs_build_dir = AbsolutePath(build_dir);
    const std::filesystem::path abs_common_dir = AbsolutePath(compile_common_dir);
    const std::filesystem::path build_runner = build_dir / "runner";

    std::vector<std::string> args = BaseDockerArgs("512m");
    args.insert(args.end(), {
        "--pids-limit", "256",
        "--memory", "1g",
        "--cpus", "2",
        "-v", abs_build_dir.string() + ":/build:rw",
        "-v", abs_common_dir.string() + ":/compile_common:ro",
        "-w", "/build",
        CompileImage(),
        "/bin/sh", script_path
    });

    if (!RunCommand(args, log_path)) {
        return false;
    }
    if (!std::filesystem::exists(build_runner, ec)) {
        AppendLog(log_path, "compile finished without producing runner binary");
        return false;
    }

    std::filesystem::create_directories(binary_output.parent_path(), ec);
    if (ec) {
        AppendLog(log_path, "failed to create binary output directory: " + ec.message());
        return false;
    }
    std::filesystem::copy_file(build_runner,
                               binary_output,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        AppendLog(log_path, "failed to copy runner binary: " + ec.message());
        return false;
    }
    const std::filesystem::perms perms =
        std::filesystem::status(build_runner, ec).permissions();
    if (!ec) {
        std::filesystem::permissions(binary_output, perms, std::filesystem::perm_options::replace, ec);
    }
    return !ec;
}

bool RunAlgorithmBinary(
    const std::filesystem::path& runner_path,
    const std::filesystem::path& input_file,
    const std::filesystem::path& output_dir,
    const std::filesystem::path& log_path)
{
    const std::filesystem::path abs_runner = AbsolutePath(runner_path);
    const std::filesystem::path abs_input = AbsolutePath(input_file);
    const std::filesystem::path abs_output_dir = AbsolutePath(output_dir);

    const std::filesystem::path sandbox_dir = MakeRunSandboxDir();
    std::error_code ec;
    std::filesystem::create_directories(sandbox_dir, ec);
    if (ec) {
        AppendLog(log_path, "failed to create run sandbox directory: " + ec.message());
        return false;
    }

    const std::filesystem::path sandbox_runner = sandbox_dir / "runner";
    const std::filesystem::path sandbox_input = sandbox_dir / "input.json";
    std::filesystem::copy_file(abs_runner,
                               sandbox_runner,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        AppendLog(log_path, "failed to stage runner in sandbox: " + ec.message());
        std::filesystem::remove_all(sandbox_dir, ec);
        return false;
    }
    const std::filesystem::perms perms =
        std::filesystem::status(abs_runner, ec).permissions();
    if (!ec) {
        std::filesystem::permissions(sandbox_runner, perms, std::filesystem::perm_options::replace, ec);
    }
    std::filesystem::copy_file(abs_input,
                               sandbox_input,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        AppendLog(log_path, "failed to stage input in sandbox: " + ec.message());
        std::filesystem::remove_all(sandbox_dir, ec);
        return false;
    }

    const std::filesystem::path abs_sandbox_dir = AbsolutePath(sandbox_dir);
    std::vector<std::string> args = BaseDockerArgs("64m");
    args.insert(args.end(), {
        "--pids-limit", "128",
        "--memory", "512m",
        "--cpus", "1",
        "-v", abs_sandbox_dir.string() + ":/sandbox:ro",
        "-v", abs_output_dir.string() + ":/output:rw",
        RunImage(),
        "/sandbox/runner", "-i", "/sandbox/input.json", "-o", "/output"
    });

    const bool ok = RunCommand(args, log_path);
    std::filesystem::remove_all(sandbox_dir, ec);
    return ok;
}

} // namespace docker_sandbox
