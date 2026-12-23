#pragma once

// Platform boundary for OS/file/process primitives used by yueshi's runtime.
// Callers use these functions instead of scattering POSIX headers or Windows
// compatibility macros across the libraries.

#include <cstdio>
#include <ctime>
#include <string>

namespace ys
{
    namespace lua
    {
        namespace platform
        {
            constexpr bool kIsWindows =
#if defined(_WIN32)
                true;
#else
                false;
#endif

            bool get_env(const char* name, std::string& value);

            // Directory for temporary files, using '/' separators so the
            // result can be embedded directly in Lua string literals.
            std::string temp_dir();

            // Atomically creates a unique empty temporary file and closes it.
            // The caller either removes it (os.tmpname) or opens it and marks
            // the handle delete-on-close (io.tmpfile).
            bool create_temp_path(std::string& path_out, std::string& err);

            // unlink(2) semantics: remove a file, return 0 or -1 (sets errno).
            int file_remove(const std::string& path);

            std::FILE* popen_pipe(const std::string& cmd, const std::string& mode);
            int pclose_pipe(std::FILE* pipe);

            struct ProcessStatus {
                bool exited{false};
                bool signaled{false};
                int code{0};
                int term_signal{0};
            };
            ProcessStatus decode_process_status(int raw_status);

            bool gmtime_utc(std::time_t t, std::tm& out);
            bool local_time(std::time_t t, std::tm& out);

            std::string default_cpath();
            std::string package_config();
        }
    }
}
