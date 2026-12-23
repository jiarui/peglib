#include "lua/platform.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ys
{
    namespace lua
    {
        namespace platform
        {
            bool get_env(const char* name, std::string& value)
            {
                if (!name) return false;
#if defined(_WIN32)
                char* buf = nullptr;
                std::size_t len = 0;
                if (_dupenv_s(&buf, &len, name) != 0 || buf == nullptr)
                    return false;
                (void)len;
                value.assign(buf);
                std::free(buf);
                return true;
#else
                const char* v = std::getenv(name);
                if (!v) return false;
                value.assign(v);
                return true;
#endif
            }

            std::string temp_dir()
            {
                std::error_code ec;
                std::filesystem::path p =
                    std::filesystem::temp_directory_path(ec);
                if (ec || p.empty())
                    p = std::filesystem::path(".");
                std::string s = p.lexically_normal().generic_string();
                while (s.size() > 1 && s.back() == '/')
                    s.pop_back();
                return s;
            }

            bool create_temp_path(std::string& path_out, std::string& err)
            {
#if defined(_WIN32)
                std::string dir =
                    std::filesystem::path(temp_dir()).string();
                for (char& c : dir)
                    if (c == '/') c = '\\';
                if (!dir.empty() && dir.back() != '\\')
                    dir.push_back('\\');
                char buf[MAX_PATH] = {};
                if (GetTempFileNameA(dir.c_str(), "ysh", 0, buf) == 0) {
                    err = "GetTempFileName failed (error " +
                          std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
                    return false;
                }
                path_out = std::filesystem::path(buf).generic_string();
                return true;
#else
                const std::string tmpl = temp_dir() + "/yueshi_XXXXXX";
                std::vector<char> mut(tmpl.begin(), tmpl.end());
                mut.push_back('\0');
                const int fd = ::mkstemp(mut.data());
                if (fd == -1) {
                    err = std::strerror(errno);
                    return false;
                }
                ::close(fd);
                path_out.assign(mut.data());
                return true;
#endif
            }

            int file_remove(const std::string& path)
            {
#if defined(_WIN32)
                return ::_unlink(path.c_str());
#else
                return ::unlink(path.c_str());
#endif
            }

            std::FILE* popen_pipe(const std::string& cmd, const std::string& mode)
            {
#if defined(_WIN32)
                const char* m = "rb";
                if (mode == "w") m = "wb";
                else if (mode != "r") m = mode.c_str();
                return ::_popen(cmd.c_str(), m);
#else
                return ::popen(cmd.c_str(), mode.c_str());
#endif
            }

            int pclose_pipe(std::FILE* pipe)
            {
                if (!pipe) return -1;
#if defined(_WIN32)
                return ::_pclose(pipe);
#else
                return ::pclose(pipe);
#endif
            }

            ProcessStatus decode_process_status(int raw_status)
            {
#if defined(_WIN32)
                if (raw_status == -1)
                    return ProcessStatus{false, false, -1, 0};
                return ProcessStatus{true, false, raw_status, 0};
#else
                if (WIFEXITED(raw_status))
                    return ProcessStatus{true, false, WEXITSTATUS(raw_status), 0};
                if (WIFSIGNALED(raw_status))
                    return ProcessStatus{false, true, 0, WTERMSIG(raw_status)};
                return ProcessStatus{false, false, raw_status, 0};
#endif
            }

            bool gmtime_utc(std::time_t t, std::tm& out)
            {
#if defined(_MSC_VER)
                return ::gmtime_s(&out, &t) == 0;
#else
                return ::gmtime_r(&t, &out) != nullptr;
#endif
            }

            bool local_time(std::time_t t, std::tm& out)
            {
#if defined(_MSC_VER)
                return ::localtime_s(&out, &t) == 0;
#else
                return ::localtime_r(&t, &out) != nullptr;
#endif
            }

            std::string default_cpath()
            {
#if defined(_WIN32)
                return "./?.dll";
#else
                return "./?.so";
#endif
            }

            std::string package_config()
            {
#if defined(_WIN32)
                return "\\\n;\n?\n!\n-";
#else
                return "/\n;\n?\n!\n-";
#endif
            }
        }
    }
}
