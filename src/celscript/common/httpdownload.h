// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "httprequest.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>

#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

namespace celestia::scripts
{

// The transport owns this while writing. It hands a sealed file to the VM
// through the completed response. Dropping it at either stage discards it.
class HttpDownload final
{
public:
    static bool validDestination(const std::string& destination)
    {
        if (destination.empty() || destination.find('\0') != std::string::npos)
            return false;
        auto path = nativePath(destination);
        return path.is_absolute() && path.has_filename() && path.filename() != "." && path.filename() != "..";
    }

    static std::shared_ptr<HttpDownload> create(const std::string& destination)
    {
        if (!validDestination(destination))
            return nullptr;
        auto file = std::shared_ptr<HttpDownload>(new HttpDownload(destination));
        if (!file->open())
            return nullptr;
        return file;
    }

    HttpDownload(const HttpDownload&) = delete;
    HttpDownload& operator=(const HttpDownload&) = delete;

    ~HttpDownload()
    {
        if (m_file)
            std::fclose(m_file);
        if (m_ownsTemporary)
        {
#ifdef _WIN32
            _wunlink(m_temporary.c_str());
#else
            ::unlink(m_temporary.c_str());
#endif
        }
    }

    bool write(const void* data, std::size_t count)
    {
        if (!m_file || m_failed)
            return false;
        if (count > MaxHttpDownloadBytes - m_size ||
            (count && std::fwrite(data, 1, count, m_file) != count))
        {
            m_failed = true;
            return false;
        }
        m_size += count;
        return true;
    }

    bool finish()
    {
        if (!m_file)
            return false;
        m_ready = std::fclose(std::exchange(m_file, nullptr)) == 0 && !m_failed;
        return m_ready;
    }

    bool commit()
    {
        if (!m_ready)
            return false;
        std::error_code ec;
        std::filesystem::rename(m_temporary, m_destination, ec);
        if (ec)
            return false;
        m_ready = m_ownsTemporary = false;
        return true;
    }

    std::size_t size() const { return m_size; }
    bool ready() const { return m_ready; }
    const std::string& destination() const { return m_name; }

private:
    static std::filesystem::path nativePath(const std::string& utf8)
    {
#ifdef _WIN32
        return std::filesystem::u8path(utf8);
#else
        return std::filesystem::path(utf8);
#endif
    }

    explicit HttpDownload(const std::string& name) :
        m_name(name),
        m_destination(nativePath(name))
    {
        // Do not extend a possibly NAME_MAX-sized filename. Give simultaneous
        // Windows name probes distinct templates, including for the same target.
        static std::atomic_uint sequence{};
        const char* prefix = m_destination.filename().native().front() == '.' ? "_cel-" : ".cel-";
        m_temporary = (m_destination.parent_path() /
                       (prefix + std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + "-XXXXXX")).native();
    }

    bool open()
    {
#ifdef _WIN32
        if (_wmktemp_s(m_temporary.data(), m_temporary.size() + 1) != 0)
            return false;
        int fd;
        if (_wsopen_s(&fd, m_temporary.c_str(), _O_CREAT | _O_EXCL | _O_BINARY | _O_WRONLY | _O_NOINHERIT,
                      _SH_DENYRW, _S_IREAD | _S_IWRITE) != 0)
            return false;
        m_ownsTemporary = true;
        m_file = _fdopen(fd, "wb");
        if (!m_file)
            _close(fd);
#else
        int fd = ::mkostemp(m_temporary.data(), O_CLOEXEC);
        if (fd < 0)
            return false;
        m_ownsTemporary = true;
        m_file = ::fdopen(fd, "wb");
        if (!m_file)
            ::close(fd);
#endif
        return m_file != nullptr;
    }

    std::string m_name;
    std::filesystem::path m_destination;
    std::filesystem::path::string_type m_temporary;
    std::FILE* m_file{};
    std::size_t m_size{};
    bool m_ownsTemporary{}, m_ready{}, m_failed{};
};

} // namespace celestia::scripts
